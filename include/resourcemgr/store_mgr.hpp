#pragma once
#include "prelude.hpp"
#include "store_client.hpp"
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <span>

// ResourceManager的一个子模块,从config读取仓库url,自身获得本机架构,系统等信息,然后处理下载请求
class StoreManager {
    mutable std::recursive_mutex m_urls; // 用以保护对urls的操作
    mutable std::shared_mutex m_dirs;    // 保护对package目录的操作,同一时间
    HostInfo host_info;                  // 本机系统信息
    std::vector<std::string> store_urls; // 仓库对应的url

public:
    struct SpecWithUrl {
        std::string url;
        PackageSpec spec;
    };
    StoreManager();
    ///@ brief 对外暴露自己的packages_mutex 锁
    /// ResourceManager在读取packages时,也需要加读取锁以保持packages目录稳定
    auto& packages_mutex() const { return m_dirs; }
    /// 给定一个spec,由此去从各个已知的url去查找包
    /// @return 如果成功,返回一个完整的package和url,
    std::optional<SpecWithUrl> find_package(const PackageSpec& spec) const;
    /// @brief 下载某个包
    /// @pre package.is_complete()
    /// @return 一个字节数组,表示下载下来的zip包,如果失败,它为空
    std::vector<char> download_package(const PackageSpec& spec) const;

    /// @brief 解压包到预定位置
    /// @param spec 包名称和版本信息
    /// @param pkg_data 以字节数组格式存储的能力zip包
    /// @return 如果失败,返回错误消息
    /// @pre spec.is_complete()
    expected<void, ErrorMsg> extract_package(
        const PackageSpec& spec, std::span<const char> pkg_data
    );

    struct AddPackageRes {
        bool actually_installed;
        PackageSpec spec;
        NLOHMANN_DEFINE_TYPE_INTRUSIVE(AddPackageRes, actually_installed, spec);
    };
    ///@ brief 添加包,并解压到指定位置
    ///@param file_type 支持的后缀名,目前仅支持 'zip', 后续考虑支持'tar.gz'或'7z'
    ///@param pkg_data 二进制的包文件
    ///@param force 如果包已存在,是否强制替换当前包
    /// @return 如果成功,则返回bool,表示这个包是否真的被安装,如果失败,返回错误消息
    [[nodiscard]]
    expected<AddPackageRes, ErrorMsg> add_package(
        std::string_view file_type, std::span<const char> pkg_data, bool force = false
    );
};
