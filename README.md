# AbilityFramework-cpp

面向机器人能力进程的 C++20 运行时框架，集中管理能力包、能力与设备资源、进程生命周期、任务状态和节点发现。检测、抓取、导航等具体功能由独立能力进程实现，框架通过 HTTP/JSON、心跳及进程管理接口组织这些能力。

本仓库整理自 **AbilityFramework remake** 的既有开发快照，适合阅读机器人应用中间层的模块划分、资源建模与进程通信实现，也可作为接入新能力时的源码参考。

**验证状态：** 以下命令依据当前源码与构建脚本给出，尚未记录在统一环境中的完整构建和实机验证结果。

## 核心概念与能力

| 概念 | 本仓库中的含义 |
| --- | --- |
| `AbilityPackage` | 以名称和语义版本组织的部署单元，包含能力定义、设备定义和可执行入口。 |
| `AbilityCRD` | 描述能力类型、配置 Schema、子能力依赖、设备依赖与对外接口信息。 |
| `AbilityCR` | 记录具体实例的配置、运行位置、子能力、设备绑定、占用关系和运行状态。 |
| `DeviceCRD` / `DeviceCR` | 描述设备类型、实例配置及独占或共享占用关系。 |
| `TaskInterface` | 以 `resume()` 推进的任务对象，具有运行、等待、完成、错误、取消等状态。 |

CRD/CR 是框架内部的数据结构，当前构建不依赖 Kubernetes。源码包含以下实现：

- **资源管理：** 扫描本地能力包和实例文件，解析 YAML/JSON、展开定义依赖并校验配置，提供实例创建、查询、删除及资源占用接口。
- **生命周期与进程管理：** 接收能力心跳，处理生命周期请求，启动能力或控制器子进程，处理进程退出和心跳超时。
- **模块通信：** 使用带来源、目标与操作字段的内部消息，支持同步请求响应和异步投递。
- **任务组织：** 提供原子任务、顺序任务、并行任务、延时、条件等待和线程池任务的 C++ 构造接口。
- **运行记录：** 使用 SQLite 保存任务状态与能力告警，并通过 HTTP 提供上报和查询接口。
- **多节点发现：** 实现 IPv4/IPv6 发现、队伍成员管理、JWT 校验、mDNS 和 Bully 选举相关逻辑；Redis 用于部分资源信息及队伍信息存储。

实现入口见 [主程序](src/main.cpp)、[资源管理器](include/resourcemgr/resource_mgr.hpp)、[任务构造接口](include/taskmgr/common_tasks.hpp) 和 [消息总线](include/messagebus/messagebus.hpp)。

## 架构与目录

```text
应用 / 能力客户端
        |
        | HTTP / JSON
        v
AbilityFramework HTTP 服务
        |
        +-- ResourceManager       包、定义、实例、资源占用
        +-- LifecycleManager      心跳、状态与生命周期请求
        +-- ControllerManager     控制器心跳与进程检查
        +-- TaskManager           任务推进与组合
        +-- TaskStatusManager     SQLite 任务记录
        +-- AbilityAlertManager   SQLite 告警记录
        +-- DiscoveryManager      节点发现、队伍与选举
        |
        +-- 内部消息总线 --> SubprocessManager --> 独立能力进程

事件调度：libuv / uvw       HTTP：cpp-httplib
配置与数据：YAML / JSON    存储：SQLite / Redis
```

| 路径 | 内容 |
| --- | --- |
| [`src/main.cpp`](src/main.cpp) | 加载配置、创建工作目录、初始化模块、注册 HTTP 路由与退出信号。 |
| [`include/`](include/) 与 [`src/`](src/) | 按管理器划分的接口和实现；同名子目录通常对应同一模块。 |
| [`src/resourcemgr/`](src/resourcemgr/) | 包扫描、CRD/CR 解析、Schema 校验、资源占用、FTP 下载与 ZIP 解包。 |
| [`src/lifecyclemgr/`](src/lifecyclemgr/) 与 [`src/subprocessmgr/`](src/subprocessmgr/) | 生命周期、子进程启动及退出处理。 |
| [`src/taskmgr/`](src/taskmgr/) 与 [`src/messagebus/`](src/messagebus/) | 任务对象、任务记录和模块通信。 |
| [`src/discoverymgr/`](src/discoverymgr/) | 网络发现、队伍管理、选举与 JWT。 |
| [`test/`](test/) | C++ 验证程序和 Python HTTP 接口联调脚本。 |
| [`config.yaml`](config.yaml) | 配置示例，部署密钥与包仓库地址使用占位值。 |
| [`xmake.lua`](xmake.lua)、[`CMakeLists.txt`](CMakeLists.txt) | 两套构建入口，依赖管理方式及测试目标不同。 |

## 构建

### 环境与依赖

当前代码使用 Linux 的 `/proc`、网络接口和进程设施；包下载端的主机信息固定为 `linux/x86_64`。请优先在 Linux 环境核验，其他系统与架构需要额外适配。

编译器及标准库需支持 C++20 的 concepts、ranges、coroutines 和 `std::span`。构建文件声明了 C++20；仓库同时保留 `expected`、`generator`、`jthread` 等兼容实现，不能据此推断已支持任意旧版本工具链。

依赖以构建文件为准：

| 用途 | 主要依赖与当前 xmake 声明 |
| --- | --- |
| 事件循环 | uvw 3.4.0、libuv 1.48.0 |
| HTTP 与下载 | cpp-httplib 0.18.7、libcurl 8.11.0 |
| 数据与校验 | nlohmann_json 3.11.3、yaml-cpp 0.8.0、json-schema-validator 2.3.0 |
| 存储 | SQLite 3.45.0+300、hiredis 1.3.0；运行资源管理需要可连接的 Redis 服务 |
| 其他 | glog 0.7.1、cxxopts 3.3.1、stduuid 1.2.3、miniz 3.0.2、jwt-cpp 0.7.1、OpenSSL 1.1.1-w |

xmake 会按声明处理依赖下载，首次配置需要访问相应依赖源。上述版本是当前脚本约束，尚未完成统一升级与兼容性验证。

### 使用 xmake

在仓库根目录执行：

```bash
git clone https://github.com/starloveyang/AbilityFramework-cpp.git
cd AbilityFramework-cpp
xmake make-version
xmake f -m debug
xmake build AbilityFramework
xmake run AbilityFramework --help
```

`xmake make-version` 从 Git 提交和当前日期生成 `include/version.hpp`，需在 Git checkout 中运行。生成头文件已被 `.gitignore` 排除。`AbilityFrameworkAux` 是内部静态库目标，`AbilityFramework` 是可执行目标；`fwk-static` 选项默认关闭。

### 使用 CMake

脚本声明的最低 CMake 版本为 3.12；以下命令示例建议使用较新的 CMake（如 3.20 及以上），并准备 PkgConfig 及可被 `find_package` 或 `pkg-config` 找到的依赖：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --target AbilityFramework -j2
./bin/AbilityFramework --help
```

CMake 生成 `build/generated/version.hpp`，可执行文件输出到根目录的 `bin/`。当前脚本还有以下要求：

- `test/CMakeLists.txt` 在配置阶段无条件执行 `find_package(absl REQUIRED)`，仅构建主程序也需要配置 Abseil。
- 主库链接 `dwarf`、`zstd` 和 ZLIB，需准备相应开发库。
- `httplib.h` 等头文件及导出的 CMake 包需要安装到编译器和 CMake 能找到的位置；自定义安装前缀可通过 `CMAKE_PREFIX_PATH` 指定。
- 两套脚本的依赖声明未完全统一。构建失败时需核对包版本、头文件搜索路径和链接库，xmake 安装的依赖不会自动完成 CMake 配置。

## 本地配置与启动

工作目录由 `ABILITY_FRAMEWORK_HOME` 指定；未设置时使用当前工作目录。框架会创建 `log/`、`packages/`、`crs/` 和 `databases/`，数据库写入任务与告警记录。建议将运行工作区放在源码目录之外。

以下示例用于已完成构建的 Linux 环境。先准备可连接的本机 Redis 服务，确认端口后填写配置；示例使用 `6379`。源码中的默认 Redis 端口为 `9090`，不会自动跟随本机 Redis 设置。

```bash
export ABILITY_FRAMEWORK_HOME="$(mktemp -d /tmp/abilityframework-demo.XXXXXX)"

cat > "$ABILITY_FRAMEWORK_HOME/config.yaml" <<'YAML'
framework_name: local_demo
http_ip: 127.0.0.1
http_port: 8080
source_urls: []
log:
  glog:
    color_log: true
    also_log_to_stderr: true
    max_log_size: 32
    stop_logging_if_full_disk: true
    log_dir: log
database:
  redis:
    host: 127.0.0.1
    port: 6379
controller_mgr:
  fetch_interval: 10
resource_mgr:
  update_interval: 10
lifecycle_mgr:
  clear_stale_heartbeats_interval: 10
discovery_mgr:
  methods:
    ipv4: false
    ipv6: false
  redis: false
  teams: []
  election:
    method: ""
    params: {}
YAML

# 使用 xmake 构建时，在源码根目录启动
xmake run AbilityFramework --config "$ABILITY_FRAMEWORK_HOME/config.yaml"
```

使用 CMake 构建时，最后一行替换为：

```bash
./bin/AbilityFramework --config "$ABILITY_FRAMEWORK_HOME/config.yaml"
```

该配置提供空能力工作区、回环 HTTP 地址，并停用发现广播发送与选举，尚无对应的启动验证记录。发现模块仍会监听 UDP 12345/12346，需使用隔离网络或主机防火墙限制访问。`discovery_mgr.redis: false` 只控制发现模块的 Redis 使用，资源管理器仍会尝试连接 Redis。

服务启动后，在另一终端查询：

```bash
curl --fail http://127.0.0.1:8080/api/hello
```

路由定义的响应文本为 `this is ability framework`。退出使用 `Ctrl+C`，入口会停止 HTTP 服务并向内部模块发送退出通知。

### 命令行参数

| 参数 | 行为 |
| --- | --- |
| `-h` / `--help` | 显示帮助后退出。 |
| `-v` / `--version` | 显示版本、Git 提交和构建日期后退出。 |
| `-c` / `--config PATH` | 指定配置文件，建议使用绝对路径。 |
| `-d` / `--dump` | 将内置默认配置以 JSON 输出到终端后退出。 |
| `-o` / `--output PATH` | 将内置默认配置以 YAML 写入文件后退出。 |
| `-V` / `--verbose N` | 设置 glog 详细日志等级。 |

内置默认配置与根目录 `config.yaml` 并不完全一致。内置模板包含示例队伍密钥，根目录配置中的 `CHANGE_ME` 与 `example.invalid` 也是占位值；接入真实节点前需替换为部署配置。

## 接口与能力接入

以下为部分已注册接口，完整请求结构应结合路由实现和 [`test/`](test/) 中的示例阅读：

| 方法与路径 | 用途 | 实现位置 |
| --- | --- | --- |
| `GET /api/hello` | 查询服务响应。 | [`src/main.cpp`](src/main.cpp) |
| `GET /api/crd`、`GET /api/cr` | 查询定义与能力实例。 | [`resource_mgr_http_apis.cpp`](src/resourcemgr/resource_mgr_http_apis.cpp) |
| `POST /api/cr` | 创建能力实例，可触发依赖准备和后续执行。 | [`resource_mgr_http_apis.cpp`](src/resourcemgr/resource_mgr_http_apis.cpp) |
| `POST/DELETE /api/cr/:id/occupation` | 申请或释放资源占用。 | [`resource_mgr_http_apis.cpp`](src/resourcemgr/resource_mgr_http_apis.cpp) |
| `POST /api/ability-heartbeat` | 上报能力心跳。 | [`lifecycle_mgr.cpp`](src/lifecyclemgr/lifecycle_mgr.cpp) |
| `POST /api/lifecycle-request` | 请求生命周期状态调整。 | [`lifecycle_mgr.cpp`](src/lifecyclemgr/lifecycle_mgr.cpp) |
| `GET /api/task/:id` | 查询调度器中的任务对象状态。 | [`task_entry.cpp`](src/taskmgr/task_entry.cpp) |
| `POST /api/task-status`、`GET /api/task/:id/status` | 上报或查询持久化任务记录。 | [`task_status_mgr.cpp`](src/taskmgr/task_status_mgr.cpp) |
| `POST/GET /api/ability-alert` | 上报或查询能力告警。 | [`abilityalert_mgr.cpp`](src/abilityalertmgr/abilityalert_mgr.cpp) |
| `GET /api/team`、`POST /api/team/join` | 查询队伍信息和加入队伍。 | [`discovery_mgr.cpp`](src/discoverymgr/discovery_mgr.cpp) |

本地能力包的目录约定：

```text
<ABILITY_FRAMEWORK_HOME>/
  config.yaml
  packages/
    <package-name>/
      <semantic-version>/
        package.yaml
        crds/
          <definition>.yaml
        bin/
          <ability-name>
  crs/
  log/
  databases/
```

接入能力需要准备包元信息、框架格式的能力/设备定义、可执行入口和实例配置，并实现对应的心跳及生命周期接口。仅复制算法脚本或模型文件还不能完成接入。扫描与入口查找实现见 [`resource_mgr.cpp`](src/resourcemgr/resource_mgr.cpp) 和 [`ability_pkg.cpp`](src/resourcemgr/ability_pkg.cpp)。

### 与 skill_library 的关系

配套的 [skill_library](https://github.com/starloveyang/skill_library) 汇集机器人原子能力、行为能力与求解模块；本仓库提供管理能力进程的框架实现。两者功能互补。

当前快照未发现直接加载 `skill_library` Python 类和其 YAML 描述的完整适配层。技能库中的 `metadata.Ab_name`、`paramaters` 等字段与本框架 `AbilityCRD` 结构不同。联合使用需要补充包封装、定义转换、参数映射、进程入口和生命周期/心跳适配，并针对具体机器人验证接口。克隆两个仓库后仍需完成这一步集成。

## 测试与当前限制

[`test/CMakeLists.txt`](test/CMakeLists.txt) 定义了 `test-cr`、`test-crd`、`test-resourcemgr`、`test-resmgr-msgbus`、`test-start-subprocess`、`test-msgbus` 和 `test-http-send-heartbeat` 等可执行目标。这些主要是独立验证和联调程序，当前没有通过 `add_test` 注册为完整的 CTest 回归套件。xmake 的测试文件只定义了 `run-expected` 目标。

Python 联调脚本使用 `requests`，部分操作会创建实例、占用资源或启动进程。运行前需阅读脚本并替换包名、实例 ID、地址和端口，先在隔离工作区联调，再接入实际能力。

当前源码边界：

- 任务组合的 C++ 接口已有实现；`TaskManager` 中 JSON 创建任务的分支仍包含演示逻辑及未完成分支，不能作为通用 JSON 工作流引擎使用。
- 心跳清理定时器读取 `/ligecy_mgr/clear_stale_heartbeats_interval`，示例配置使用 `lifecycle_mgr`。当前会回退到默认的 10 秒，修改示例中的这一项不会按预期影响该定时器。
- 包下载目标架构固定，跨架构部署、依赖升级、故障恢复和长期运行稳定性仍需独立验证。
- 当前服务直接注册配置读取与内部测试消息接口，未见覆盖所有 HTTP 路由的统一鉴权。配置接口可能返回部署密钥，内部消息接口可转发进程操作。请限定在受控本机或隔离网络中运行，接入共享环境前补齐接口鉴权、敏感字段过滤及访问控制。
- 包解压与能力进程执行使用框架进程的权限。仅加载可信能力包，生产使用前需进一步核验包内容、路径与执行权限。

## 来源与第三方声明

原项目名称为 **AbilityFramework remake**。源码保留已有作者、版权和第三方声明。

| 文件或组件 | 已保留的来源信息 |
| --- | --- |
| [`include/util/ada_url.hpp`](include/util/ada_url.hpp)、[`src/util/ada_url.cpp`](src/util/ada_url.cpp) | 来自 [ada-url/ada](https://github.com/ada-url/ada) 的 URL 解析代码，保留原 README 中的来源说明及文件内注释。 |
| [`include/util/semver.hpp`](include/util/semver.hpp) | [Neargye/semver](https://github.com/Neargye/semver)，文件包含 MIT 许可及 Daniil Goncharov、Alexander Gorbunov 的版权声明。 |
| [`include/util/mdns.h`](include/util/mdns.h) | [mjansson/mdns](https://github.com/mjansson/mdns)，文件标注 Mattias Jansson 与 Public Domain。 |
| [`include/util/generator.hpp`](include/util/generator.hpp) | 文件标注为 `std::generator` 提案 P2502R2 的参考实现。 |
| [`include/util/scope.hpp`](include/util/scope.hpp) | 保留文件中的 GNU Toolchain Authors 版权及许可声明。 |

当前仓库没有统一的项目级 `LICENSE`。各第三方组件遵循其自身声明，项目其余代码的使用与再分发授权需向对应权利方确认。
