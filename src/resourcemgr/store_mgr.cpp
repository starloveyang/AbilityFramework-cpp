#include "resourcemgr/store_mgr.hpp"
#include "util/global_vars.hpp"
#include "util/make_uuid.hpp"
#include "util/scope.hpp"
#include <glog/logging.h>
#include <miniz/miniz.h>
#include <yaml-cpp/yaml.h>

using Path = std::filesystem::path;

namespace {
std::vector<std::string> read_store_urls() {
    std::vector<std::string> res = global_vars::get_config<std::vector<std::string>>("/source_urls");
    return res;
} // 仓库对应的url
} // namespace

StoreManager::StoreManager()
    : host_info{.arch = "x86_64", .os = "linux"}
    , store_urls{read_store_urls()} {}

auto StoreManager::find_package(const PackageSpec& spec) const -> std::optional<SpecWithUrl> {
    std::lock_guard _lk(m_urls);
    for (const auto& url : store_urls) {
        auto cli = StoreClient::make(host_info, url);
        if (!cli) {
            LOG(INFO) << "make client for " << url << " failed";
            continue;
        }
        auto opt_spec = cli->find_package(spec);
        if (!opt_spec) {
            LOG(INFO) << "no package of " << nlohmann::json(spec).dump() << " found in " << url;
            continue;
        }
        return SpecWithUrl{url, *opt_spec};
    }
    LOG(WARNING) << "none of urls have package of " << nlohmann::json(spec).dump();
    return {};
}

std::vector<char> StoreManager::download_package(const PackageSpec& spec) const {
    std::lock_guard _lk(m_urls);
    for (const auto& url : store_urls) {
        auto cli = StoreClient::make(host_info, url);
        if (!cli) {
            LOG(INFO) << "make client for " << url << " failed";
            continue;
        }
        auto opt_spec = cli->find_package(spec);
        if (!opt_spec) {
            LOG(INFO) << "no package of " << nlohmann::json(spec).dump() << " found in " << url;
            continue;
        }
        auto res = cli->download(*opt_spec);
        if (res.empty()) {
            LOG(INFO) << "download from " << url << "failed";
            continue;
        }
        return res;
    }
    LOG(WARNING) << "none of urls have package of " << nlohmann::json(spec).dump();
    return {};
}

namespace {
auto make_temp_path() {
    auto id = make_uuid();
    return std::filesystem::temp_directory_path() / to_string(id);
}

expected<void, ErrorMsg> unzip(std::span<const char> data, const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) {
        if (!std::filesystem::create_directories(path)) {
            return unexpected("Failed to create target directory: " + path.string());
        }
    }
    mz_zip_archive zip_archive = {};
    mz_bool status = mz_zip_reader_init_mem(&zip_archive, data.data(), data.size(), 0);
    if (!status) { return unexpected("Failed to initialize ZIP archive"); }
    // 获取 ZIP 包中文件的数量
    int file_count = mz_zip_reader_get_num_files(&zip_archive);
    // 遍历 ZIP 包中的文件和目录
    for (int i = 0; i < file_count; ++i) {
        mz_zip_archive_file_stat file_stat;
        if (!mz_zip_reader_file_stat(&zip_archive, i, &file_stat)) {
            mz_zip_reader_end(&zip_archive);
            return unexpected{"Failed to get file information for index " + std::to_string(i)};
        }
        // 计算目标路径
        std::filesystem::path target_path = path / file_stat.m_filename;
        // 如果是目录，创建目录
        if (mz_zip_reader_is_file_a_directory(&zip_archive, i)) {
            if (!std::filesystem::exists(target_path)) {
                if (!std::filesystem::create_directories(target_path)) {
                    mz_zip_reader_end(&zip_archive);
                    return unexpected{"Failed to create directory: " + target_path.string()};
                }
            }
            continue;
        }
        // 如果是文件，解压并写入
        size_t uncompressed_size = file_stat.m_uncomp_size;
        std::vector<char> file_data(uncompressed_size);

        if (!mz_zip_reader_extract_to_mem(&zip_archive, i, file_data.data(), file_data.size(), 0)) {
            mz_zip_reader_end(&zip_archive);
            return unexpected{"Failed to extract file: " + std::string(file_stat.m_filename)};
        }
        // 确保父目录存在
        std::filesystem::create_directories(target_path.parent_path());
        // 写入文件到目标路径
        std::ofstream ofs(target_path, std::ios::binary);
        if (!ofs) {
            mz_zip_reader_end(&zip_archive);
            return unexpected{"Failed to write to file: " + target_path.string()};
        }
        ofs.write(file_data.data(), file_data.size());
        ofs.close();
        // 设置可执行权限
        try {
            std::filesystem::permissions(
                target_path,
                std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec
                    | std::filesystem::perms::others_exec,
                std::filesystem::perm_options::add
            );
        }
        catch (const std::exception& e) {
            mz_zip_reader_end(&zip_archive);
            return unexpected{
                "Failed to set executable permissions for file: " + target_path.string()
            };
        }
    }
    mz_zip_reader_end(&zip_archive);
    return {};
}

} // namespace

expected<void, ErrorMsg> StoreManager::extract_package(
    const PackageSpec& spec, std::span<const char> pkg_data
) {
    scope_fail _report([&spec]() { LOG(WARNING) << "when extracting package" << spec.package; });
    if (!spec.is_complete()) { throw std::invalid_argument("spec is not complete"); }
    auto destinated_path = global_vars::packages_path() / spec.package / spec.version;
    if (exists(destinated_path)) {
        return unexpected{"already exists path " + destinated_path.string()};
    }
    create_directories(destinated_path.parent_path());
    auto tmp_path = make_temp_path();
    // 先解压到临时目录
    if (auto res = unzip(pkg_data, tmp_path); !res) { return res; };

    // 将包从临时目录复制到最终目录
    rename(tmp_path, destinated_path);
    return {};
}

namespace {
expected<YAML::Node, ErrorMsg> read_yaml_from_file(std::filesystem::path path) noexcept {
    try {
        auto path_str = path.string();
        return YAML::LoadFile(path_str);
    }
    catch (std::exception& e) {
        return make_unexpected("error reading yaml from ", path, " : ", e.what());
    }
}

expected<PackageSpec, ErrorMsg> read_package_spec_from_yaml(const YAML::Node& y) {
    PackageSpec res;
    if (y["name"].IsNull()) { return make_unexpected("needs /", "name"); }
    res.package = y["name"].as<std::string>();
    if (y["version"].IsNull()) { return make_unexpected("needs /", "version"); }
    res.version = y["version"].as<std::string>();
    return res;
}

std::filesystem::path find_package_yaml_in_deeper(const Path& p) {
    if (!is_directory(p)) { return {}; }
    for (const auto& e : std::filesystem::directory_iterator(p)) {
        if (!e.is_directory()) { continue; }
        if (exists(e.path() / "package.yaml")) { return e.path(); }
    }
    return {};
}

}; // namespace
auto StoreManager::add_package(
    std::string_view file_type, std::span<const char> pkg_data, bool force
) -> expected<AddPackageRes, ErrorMsg> {
    if (file_type != "zip") { throw std::invalid_argument("currently only zip is supported"); }

    // 先解压到临时目录
    auto tmp_path = make_temp_path();
    if (auto res = unzip(pkg_data, tmp_path); !res) { return res.error(); };

    auto package_yaml_path = tmp_path / "package.yaml";
    if (!exists(package_yaml_path)) {
        // 没有发现 tmp_path/package.yaml
        // 检查一下, 是不是解压成了 tmp_path/xxxx/package.yaml,
        // 如果是,那么 tmp_path/xxxx 才应该是真正的包路径
        auto deep_path = find_package_yaml_in_deeper(tmp_path);
        if (deep_path.empty()) { return unexpected{"need /package.yaml in package"}; }
        tmp_path = deep_path;
        package_yaml_path = tmp_path / "package.yaml";
    }

    auto spec = read_yaml_from_file(package_yaml_path).and_then(read_package_spec_from_yaml);
    if (!spec) { return spec.error(); }

    auto dest_path = global_vars::packages_path() / spec->package / spec->version;

    std::lock_guard _lk(m_dirs);
    bool package_already_exists = exists(dest_path) && exists(dest_path / "package.yaml");
    // 如果包已经存在了
    if (package_already_exists && (!force)) {
        return AddPackageRes{.actually_installed = false, .spec = *spec};
    }
    // 如果force,就先删除原有的包,再替换为新的
    create_directories(dest_path.parent_path());
    remove_all(dest_path);
    rename(tmp_path, dest_path);

    return AddPackageRes{.actually_installed = true, .spec = *spec};
}
