#include "abilityalertmgr/abilityalert_mgr.hpp"
#include "messagebus/add_test_api_for_http.hpp"
#include "prelude.hpp"
#include <filesystem>
#include <glog/logging.h>
#include <iostream>
#include <uvw.hpp>

#include "controllermgr/controller_mgr.hpp"
#include "discoverymgr/discovery_mgr.hpp"
#include "lifecyclemgr/lifecycle_mgr.hpp"
#include "resourcemgr/resource_mgr.hpp"
#include "subprocessmgr/subprocess_mgr.hpp"
#include "taskmgr/task_mgr.hpp"

#include "messagebus/messagebus.hpp"
// #include "taskmgr/task_mgr_messagebus.hpp"

#include "taskmgr/task_status_mgr.hpp"
#include "util/arg_parser.hpp"
#include "util/global_vars.hpp"
#include "util/handle_error_to_http.hpp"
#include "util/jthread.hpp"

using namespace std::chrono_literals;
namespace {
void configure_glog(const std::string& log_dir) {
    FLAGS_colorlogtostderr = global_vars::get_config<bool>("/log/glog/color_log", true);
    FLAGS_alsologtostderr = global_vars::get_config<bool>("/log/glog/also_log_to_stderr", true);
    FLAGS_log_dir = log_dir;
    FLAGS_max_log_size
        = global_vars::get_config<int>("/log/glog/max_log_size", 1024); // 最大日志大小为 1 G
    FLAGS_stop_logging_if_full_disk = global_vars::get_config<bool>(
        "/log/glog/stop_logging_if_full_disk", true
    ); // 当磁盘被写满时，停止日志输出
    google::InitGoogleLogging("AbilityFramework-cpp");
    google::InstallFailureSignalHandler();
}

void init_workspace_paths(const std::filesystem::path& path) {
    std::error_code ec;
    create_directories(path, ec);
    if (ec) {
        LOG(ERROR) << "failed making workspace directory on " << path << " : " << ec.message();
        exit(-1);
    }
    create_directories(path / "log", ec);
    if (ec) {
        LOG(ERROR) << "failed making log directory: " << ec.message();
        exit(-1);
    }
    create_directories(path / "packages", ec);
    if (ec) {
        LOG(ERROR) << "failed making packages directory: " << ec.message();
        exit(-1);
    }
    create_directories(path / "crs", ec);
    if (ec) {
        LOG(ERROR) << "failed making crs directory: " << ec.message();
        exit(-1);
    }
    create_directories(path / "databases", ec);
    if (ec) {
        LOG(ERROR) << "failed making crs directory: " << ec.message();
        exit(-1);
    }
}

auto make_timer(uvw::loop& loop, auto interval, auto&& f) {
    auto timer = loop.resource<uvw::timer_handle>();
    timer->on<uvw::timer_event>([cb = f](const uvw::timer_event& ev, uvw::timer_handle& self) {
        try {
            cb();
        }
        catch (std::exception& e) {
            LOG(ERROR) << "timer callback failed: " << e.what();
        }
    });
    timer->start(50ms, interval);
    return timer;
}

void build_api_hello(httplib::Server& server) {
    server.Get("/api/hello", [](const auto& req, httplib::Response& res) {
        res.set_content("this is ability framework", "text/plain");
    });
}

} // namespace

namespace message_bus {
namespace {
template <typename... Ts>
void add_modules(const Ts&... args) {
    (message_bus::add_module(args), ...);
}

} // namespace
} // namespace message_bus

void build_api_config(httplib::Server& server){
    using namespace httplib;
    server.Get("/api/config", [](const Request& req, Response& res) {
        std::filesystem::path config_path = global_vars::config_path();
        if (!exists(config_path)) {
            res.status = 404;
            res.set_content("config file not exist: " + config_path.string(), "text/plain");
            return;
        }
        try {
            YAML::Node config = YAML::LoadFile(config_path.string());
            nlohmann::json json_config = yaml_to_json(config);
            res.set_content(json_config.dump(2), "application/json");
            return;
        }
        catch (const std::exception& e) {
            res.status = 500;
            res.set_content(std::string("failed to parse config: ") + e.what(), "text/plain");
            return;
        }
    });
}

using std::make_shared;
int main(int argc, const char* argv[]) {
    ProgramOptions options;
    try {
        options = parse_arguments(argc, argv);
    }
    catch (const std::exception& e) {
        LOG(ERROR) << e.what();
        return 1;
    }
    // -h
    if (options.show_help) {
        std::cout << options.help_info << std::endl;
        return 0;
    }
    // -v
    if (options.show_version) {
        std::cout << options.version_info << std::endl;
        return 0;
    }
    // -d
    if (options.dump_default) {
        YAML::Node d_config = YAML::Load(options.default_config);
        nlohmann::json json_d_config = yaml_to_json(d_config);
        std::cout << json_d_config.dump(2) << std::endl;
        return 0;
    }
    // -o
    if (!options.output_file.empty()) {
        std::ofstream ofs(options.output_file);
        if (!ofs) {
            std::cerr << "写入配置文件失败: " << options.output_file << std::endl;
            return 1;
        }
        ofs << options.default_config;
        std::cout << "默认配置已写入: " << options.output_file << std::endl;
        return 0;
    }
    // --verbose
    if(options.verbose_log > 0){
        google::SetVLOGLevel("*",options.verbose_log);
    }
    // -c
    if (!options.config_file.empty()) {
        LOG(INFO) << "使用配置文件: " << options.config_file;
        global_vars::init(options.config_file);
    }
    else { global_vars::init(); }

    init_workspace_paths(global_vars::home_path());
    configure_glog(global_vars::log_path());

    LOG(WARNING) << "hello, ability framework remake !!";
    // 读取环境变量,然后从该目录读取config
    // ...

    // 初始化 libuv 事件循环
    auto loop = uvw::loop::get_default();
    CHECK_NOTNULL(loop);

    // 初始化各个模块
    auto resource_mgr = make_shared<ResourceManager>();
    auto subproccess_mgr = make_shared<SubprocessManager>(loop);
    auto lifecycle_mgr = make_shared<LifecycleManager>();
    auto task_mgr = make_shared<TaskManager>(loop);
    auto task_status_mgr = make_shared<TaskStatusManager>();
    auto controller_mgr = make_shared<ControllerManager>();
    auto discovery_mgr = make_shared<DiscoveryManager>(loop);
    auto abilityalert_mgr = make_shared<AbilityAlertManager>();

    // 向消息总线注册各个模块
    // 注意, taskmgr必须为第一个参数
    message_bus::add_modules(
         task_mgr, lifecycle_mgr,resource_mgr, subproccess_mgr, task_status_mgr, controller_mgr
    );

    // 初始化http服务器
    httplib::Server http_server;
    http_server.set_exception_handler(handle_error_to_http);
    http_server.set_payload_max_length(100 * 1024 * 1024); // 限额100M
    build_api_hello(http_server);
    build_api(lifecycle_mgr, http_server);
    build_api(controller_mgr, http_server);
    build_api(task_mgr, http_server);
    build_api(task_status_mgr, http_server);
    build_api(resource_mgr, http_server);
    build_api(discovery_mgr, http_server);
    build_api(abilityalert_mgr, http_server);
    build_api_config(http_server);
    message_bus::add_test_api(http_server);

    int update_resource_mgr_interval
        = global_vars::get_config<int>("/resource_mgr/update_interval", 10);
    int clear_stale_heartbeats_interval
        = global_vars::get_config<int>("/ligecy_mgr/clear_stale_heartbeats_interval", 10);
    auto t_update_resource_mgr
        = make_timer(*loop, std::chrono::seconds(update_resource_mgr_interval), [resource_mgr]() {
              resource_mgr->update();
          });
    auto t_clear_stale_heartbeats = make_timer(
        *loop, std::chrono::seconds(clear_stale_heartbeats_interval),
        [lifecycle_mgr]() { lifecycle_mgr->clear_stale_heartbeats(); }
    );
    // 启动http服务器
    jthread th_http_server([&http_server]() {
        const std::string HTTP_IP = global_vars::get_config<std::string>("/http_ip", "0.0.0.0");
        const int HTTP_PORT = global_vars::get_config<int>("/http_port", 8080);
        bool success = http_server.bind_to_port(HTTP_IP, HTTP_PORT);
        CHECK(success) << "http server bind ip " << HTTP_IP << " port " << HTTP_PORT << " failed";
        LOG(WARNING) << "http server start at ip " << HTTP_IP << " port " << HTTP_PORT;
        http_server.listen_after_bind();
        LOG(INFO) << "http_server stopped";
    });

    // 设置信号接收器
    auto signal_handler = loop->resource<uvw::signal_handle>();
    signal_handler->on<uvw::signal_event>(
        [&http_server, loop](const uvw::signal_event& ev, uvw::signal_handle& self) {
            LOG(ERROR) << "SIGINT received, shutting down";
            http_server.stop();
            message_bus::stop_all_modules();
            // 这里应当启动各个模块的收尾工作
            // 收尾结束后,uv loop就可以停止了
            loop->stop();
        }
    );
    signal_handler->start(SIGINT);

    // 运行事件循环
    loop->run();
    LOG(WARNING) << "ability framework main finish";
}
