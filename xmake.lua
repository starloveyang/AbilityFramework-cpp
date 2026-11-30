add_rules("mode.debug","mode.release")
add_languages("c++20")
set_policy("package.install_locally", true)

add_cxxflags("gcc::-fcoroutines","gcc::-pthread")

add_requires("glog v0.7.1","nlohmann_json","yaml-cpp 0.8.0","hiredis v1.3.0")
-- 其为json-schema-validator的依赖, 这样可以固定版本
add_requireconfs("nlohmann_json", {version = "v3.11.3"})

add_requires("uvw v3.4.0","json-schema-validator 2.3.0","cpp-httplib v0.18.7","cxxopts v3.3.1")
add_requires("stduuid v1.2.3",{configs = {span = true}})

add_requires("libcurl 8.11.0","openssl","sqlite3 3.45.0+300","jwt-cpp v0.7.1")
add_requireconfs("openssl", {version = "1.1.1-w"})
add_requireconfs("libuv", {version = "v1.48.0"})

add_requires("miniz 3.0.2",{configs = {cmake = true}})

add_includedirs("include")

-- 如果是,则在链接框架时以全静态方式链接所有库
option("fwk-static")
    set_default(false)
    add_ldflags("-static")
    set_showmenu(true)
    set_description("以静态方式链接所有库,用于交叉编译")
option_end()

target("AbilityFrameworkAux")
    set_kind("static")
    set_default(false)
    add_packages(
        "glog","nlohmann_json","yaml-cpp","openssl","cxxopts","sqlite3",
        "uvw","stduuid","json-schema-validator","hiredis","libcurl","miniz","cpp-httplib","jwt-cpp",{public=true})
    add_files("src/**.cpp")
    remove_files("src/main.cpp")

target("AbilityFramework")
    set_kind("binary")
    add_deps("AbilityFrameworkAux")
    add_files("src/main.cpp")
    add_options("fwk-static")

includes("test")

task("make-version")
    on_run(function()
        cprint("${green}make versions")
        local config = {}
        local function set_var_from_cmd(varname, cmd)
            local out,err = os.iorun(cmd)
            config[varname] = string.trim(out)
            cprintf("${blue}  -- %s is %s\n", varname, config[varname])
        end
        set_var_from_cmd("@BUILD_DATE@","date +%Y-%m-%d")
        set_var_from_cmd("@GIT_COMMIT_HASH@","git rev-parse --short HEAD")

        local input_config = io.readfile("include/util/version.hpp.in")
        local output_config = input_config
        for k, v in pairs(config) do
            output_config = string.gsub(output_config,k,v)
        end
        cprint("${blue}  -- write to include/version.hpp")
        if os.exists("include/version.hpp") then
            local current_output = io.readfile("include/version.hpp")
            if current_output == output_config then
                cprint("${green}output config alread generated, no updates")
                return
            end
        end
        io.writefile("include/version.hpp",output_config)
        cprint("${green}write to include/version.hpp complete")
    end)
    set_menu {
                -- 设置菜单用法
                usage = "xmake make-version [options]"
                -- 设置菜单描述
            ,   description = "generate include/version.hpp"

                -- 设置菜单选项，如果没有选项，可以设置为{}
            ,   options = { }
            }
