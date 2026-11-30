#include "subprocessmgr/subprocess_mgr.hpp"
#include <glog/logging.h>
#include <uvw.hpp>

namespace {
void configure_glog(const char* argv0) {
    FLAGS_colorlogtostderr = true;
    FLAGS_alsologtostderr = true;
    FLAGS_max_log_size = 1024;              // 最大日志大小为100M
    FLAGS_stop_logging_if_full_disk = true; // 当磁盘被写满时，停止日志输出
    google::InitGoogleLogging(argv0);
    google::InstallFailureSignalHandler();
}
} // namespace

int main(int argc, const char** argv) {
    configure_glog(argv[0]);
    // 初始化 libuv 事件循环
    auto loop = uvw::loop::get_default();
    CHECK_NOTNULL(loop);
    SubprocessManager mgr(loop);
    auto id = mgr.start_process(
        "bin/test-cr", {}, // 命令行参数
        {},                // 环境变量
        [loop](const uvw::exit_event&) {
            LOG(INFO) << "subprocess exited shutting down loop";
            loop->walk([](auto&& sub) { sub.close(); });
            LOG(INFO) << "loop shut down";
        },
        {{"kind", "test"}} // 标签
    );
    LOG(INFO) << "loop run";
    loop->run();
    LOG(INFO) << "loop finish";
}
