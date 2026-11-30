#include "util/arg_parser.hpp"
#include "version.hpp"
#include <iostream>

static const std::string default_config_text = R"(framework_name:               # 框架名
http_ip: 0.0.0.0              # 框架HTTP服务IP
http_port: 8080               # 框架HTTP服务端口

source_urls:                  # 能力包下载地址列表

discovery_mgr:                # discovery模块配置
  methods:                    # 网络发现方式
    ipv4: true
    ipv6: false
  teams:
    - teamName: team 1
      teamID: 3DF3A930-B100-5F8E-BE60-5884D55E5B70
      secret: 123456789
    - teamName: team 2
      teamID: 3DF3A930-B100-5F8E-BE60-5884D55E5B71
      secret: 234567890

log:                            # 日志配置
  glog:                         # glog配置
    color_log: true             # 彩色日志
    also_log_to_stderr: true    # 同时输出到stderr和日志文件
    max_log_size: 1024          # 日志文件最大大小，单位 MB
    stop_logging_if_full_disk: true # 磁盘满时停止写入
    log_dir: log

database:                     # 数据库配置
  redis:                      # redis配置
    host: localhost
    port: 9090

controller_mgr:               # controller模块配置
  fetch_interval: 10          # 定时任务 fetch_and_check_abilities

resource_mgr:
  update_interval: 10         # 定时任务 update

lifecycle_mgr:                # lifecycle模块配置
  clear_stale_heartbeats_interval: 10  # 定时任务 clear_stale_heartbeats
)";

static const std::string version_info_ = std::string("AbilityFramework ") + VERSION_STRING
                                       + " (git commit " + GIT_COMMIT_HASH + ", built on "
                                       + BUILD_DATE + ")";

ProgramOptions parse_arguments(int argc, const char* argv[]) {
    ProgramOptions options;
    options.default_config = default_config_text;

    try {
        cxxopts::Options cxx_options("AbilityFramework", "能力框架：支持配置加载与默认配置导出");

        cxx_options.add_options()
            ("h,help", "显示帮助信息")
            ("v,version", "显示版本信息")
            ("c,config", "指定配置文件(arg : 配置文件名或路径)", cxxopts::value<std::string>())
            ("d,dump", "输出默认配置到终端")
            ("o,output", "输出默认配置到文件(arg : 配置文件名)", cxxopts::value<std::string>())
            ("V,verbose", "打印繁复日志", cxxopts::value<int>()->default_value("0"));

        auto result = cxx_options.parse(argc, argv);

        if (result.count("help")) {
            options.show_help = true;
            options.help_info = cxx_options.help();
            return options;
        }
        if (result.count("version")) {
            options.show_version = true;
            options.version_info = version_info_;
        }
        if (result.count("config")) { options.config_file = result["config"].as<std::string>(); }
        if (result.count("dump")) { options.dump_default = true; }
        if (result.count("output")) { options.output_file = result["output"].as<std::string>(); }
        if (result.count("verbose")) { options.verbose_log = result["verbose"].as<int>(); }
    }
    catch (const std::exception& e) {
        throw std::runtime_error(std::string("参数解析错误: ") + e.what());
    }
    return options;
}
