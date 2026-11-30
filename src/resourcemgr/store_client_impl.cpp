#include "ftp_client.hpp"
#include "resourcemgr/store_client.hpp"
#include "util/ada_url.hpp"
#include <glog/logging.h>
#include <httplib.h>

namespace {
/// @brief 目前的实现方式是要求版本完全匹配,尚未有wildcard机制
/// @return 该文件是否为对应版本
bool version_match(std::string_view filename, std::string_view version) {
    return filename.find(version) != std::string_view::npos;
}

// FTP 客户端实现
class ClientImplFtp : public StoreClient {
    HostInfo host_info;
    FtpClient cli;

public:
    std::string url() const noexcept override { return cli.base_url; };
    std::optional<PackageSpec> find_package(const PackageSpec& spec) const override {
        auto dir = strjoin(host_info.arch, '/', host_info.os, '/', spec.package);
        auto filenames = cli.list_files(dir);
        if (!filenames) {
            LOG(ERROR) << "find package from " << url() << " failed: " << filenames.error();
            return {};
        }
        for (const auto& filename : *filenames) {
            if (filename.ends_with(".zip") && version_match(filename, spec.version)) {
                return spec;
            }
        }

        return {};
    }
    std::vector<char> download(const PackageSpec& spec) const override {

        auto path = strjoin(
            host_info.arch, '/', host_info.os, '/', spec.package, '/', spec.version, ".zip"
        );

        auto data = cli.download_file(path);
        if (!data) {
            LOG(ERROR) << "download from " << url() << " failed: " << data.error();
            return {};
        }
        return std::move(data).value();
        ;
    }

    static std::unique_ptr<ClientImplFtp> make(
        const HostInfo& host_info, const ada::url_aggregator& url
    ) {
        auto ftp_cli = std::make_unique<ClientImplFtp>();
        ftp_cli->host_info = host_info;
        ftp_cli->cli.base_url = strjoin("ftp://", url.get_host());
        if (!url.get_username().empty()) { ftp_cli->cli.username = url.get_username(); }
        if (!url.get_password().empty()) { ftp_cli->cli.username = url.get_password(); }
        return ftp_cli;
    }

};


// HTTP 客户端实现
class ClientImplHttp : public StoreClient {
    HostInfo host_info;
    std::string base_url;

public:
    std::string url() const noexcept override { return base_url; };
    
    // HTTP方式：直接尝试下载，如果返回404说明不存在
    // 如 testability.company.com-0.1.0-x86_64.zip,
    // 它的详细地址为 /packages/t/testability.company.com/0.1.0/testability.company.com-0.1.0-x86_64.zip
    std::optional<PackageSpec> find_package(const PackageSpec& spec) const override {
        auto package_name = spec.package + "-" + spec.version + "-" + host_info.arch + ".zip";
        auto package_path = strjoin("/packages/", std::string(1, spec.package[0]), "/", spec.package, "/", spec.version, "/", package_name);
        // LOG(INFO) << "http find package: " << package_name << " from " << url() << " path: " << package_path;
        httplib::Client cli(base_url);
        auto res = cli.Head(package_path);
        if (res && res->status == 200) {
            LOG(INFO) << "find package: " << package_name << " from " << url() << " path: " << package_path << " success";
            return spec;
        }
        LOG(ERROR) << "find package: " << package_name << " from " << url() << " path: " << package_path << " failed";
        return {};
    }
    
    std::vector<char> download(const PackageSpec& spec) const override {
        auto package_name = spec.package + "-" + spec.version + "-" + host_info.arch + ".zip";
        auto package_path = strjoin("/packages/", std::string(1, spec.package[0]), "/", spec.package, "/", spec.version, "/", package_name);
        // LOG(INFO) << "http download package: " << package_name << " from " << url() << " path: " << package_path;
        httplib::Client cli(base_url);
        auto res = cli.Get(package_path);
        if (!res || res->status != 200) {
            LOG(ERROR) << "http download package: " << package_name << " failed from " << url() << " path: " << package_path;
            return {};
        }
        // 下载成功，返回数据
        std::vector<char> data(res->body.begin(), res->body.end());
        LOG(INFO) << "http download package: " << package_name << " success from " << url() << " path: " << package_path;
        return data;
    }
    
    static std::unique_ptr<ClientImplHttp> make(
        const HostInfo& host_info, const ada::url_aggregator& url
    ) {
        auto http_cli = std::make_unique<ClientImplHttp>();
        http_cli->host_info = host_info;
        http_cli->base_url = strjoin("http://", url.get_host());
        return http_cli;
    }
};

} // namespace


std::unique_ptr<StoreClient> StoreClient::make(
    const HostInfo& host_info, std::string_view base_url
) {
    auto url = ada::parse(base_url);
    if (!url) {
        LOG(ERROR) << "parse url " << base_url << " failed";
        return nullptr;
    }
    if (url->get_protocol() == "ftp:") { return ClientImplFtp::make(host_info, *url); }
    if (url->get_protocol() == "http:") { return ClientImplHttp::make(host_info, *url); }
    LOG(ERROR) << "StoreClient::make invalid protocol_type: " << url->get_protocol();
    return nullptr;
}
