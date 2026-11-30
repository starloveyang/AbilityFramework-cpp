#include "util/await_expected.hpp"
#include "util/scope.hpp"
#include <glog/logging.h>

RunExpected<int, std::string> err1() {
    scope_exit _do{[fname = __func__]() { LOG(INFO) << fname << " finish"; }};
    LOG(INFO) << "enter " << __func__;
    co_return unexpected{"err1"};
}

RunExpected<int, std::string> test1() {
    LOG(INFO) << "enter " << __func__;
    scope_exit _do{[fname = __func__]() { LOG(INFO) << fname << " finish"; }};
    co_return 1;
}

RunExpected<int, std::string> test2() {
    LOG(INFO) << "enter " << __func__;
    scope_exit _do{[fname = __func__]() { LOG(INFO) << fname << " finish"; }};
    auto r1 = co_await test1().run();
    co_return 1;
}
RunExpected<int, std::string> test_err() {
    LOG(INFO) << "enter " << __func__;
    scope_exit _do{[fname = __func__]() { LOG(INFO) << fname << " finish"; }};
    auto r1 = co_await err1().run();
    co_return 1;
}

RunExpected<int, std::string> test_or_op() {
    LOG(INFO) << "enter " << __func__;
    scope_exit _do{[fname = __func__]() { LOG(INFO) << fname << " finish"; }};
    auto r1 = co_await (std::optional<int>{1} || unexpected{"never occur"});
    co_return 1;
}

RunExpected<int, std::string> test_or_op_err() {
    LOG(INFO) << "enter " << __func__;
    scope_exit _do{[fname = __func__]() { LOG(INFO) << fname << " finish"; }};
    auto r1 = co_await (std::optional<int>{} || unexpected{"empty optional"});
    co_return 1;
}
std::string show(const expected<int, std::string>& ev) {
    if (ev) { return std::to_string(*ev); }
    return ev.error();
}
void configure_glog(const char* argv0) {
    FLAGS_colorlogtostderr = true;
    FLAGS_alsologtostderr = true;
    google::InitGoogleLogging(argv0);
    google::InstallFailureSignalHandler();
}
int main(int argc, const char** argv) {
    configure_glog(argv[0]);
    LOG(INFO) << "test1: " << show(test1().run());
    LOG(INFO) << "";
    LOG(INFO) << "err1: " << show(err1().run());
    LOG(INFO) << "";
    LOG(INFO) << "test2: " << show(test2().run());
    LOG(INFO) << "";
    LOG(INFO) << "test_err: " << show(test_err().run());
    LOG(INFO) << "";
    LOG(INFO) << "test_or_op: " << show(test_or_op().run());
    LOG(INFO) << "";
    LOG(INFO) << "test_or_op: " << show(test_or_op_err().run());
}
