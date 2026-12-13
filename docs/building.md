# 从源码构建 FlowSQL

默认构建生成服务程序、插件、Web 控制台、数据探索和 Python Worker。自动安装系统依赖支持 **Ubuntu 24.04，Linux x86_64**。构建要求 CMake 3.28+ 和 Python 3.11+。

在仓库根目录执行：

```bash
cmake -B build src
cmake --build build -j$(nproc)
./start.sh
```

首次配置和构建需要访问 Ubuntu 软件源、PyPI、npm，以及所选第三方源码下载站点。CMake 会列出缺失的系统包，只安装缺失项；依赖已满足时不运行 apt。普通用户需要可用的非交互 sudo 授权；可先在终端执行 `sudo -v`，再运行 CMake。无需使用 sudo 编译整个项目。权限不足、软件源失败、安装失败或安装后仍缺包，配置直接失败。

## 系统依赖

除编译器、make、pkg-config、patch、Git、curl、CA 和 Python 开发工具外，系统依赖还包括以下开发包。

| 能力 | Ubuntu 开发包 |
| --- | --- |
| 加密与 Baseline | `libssl-dev libicu-dev` |
| 数据库驱动 | `libmysqlclient-dev libpq-dev` |
| Kafka 认证与压缩 | `libcurl4-openssl-dev libsasl2-dev libsasl2-modules-gssapi-mit libkrb5-dev krb5-user zlib1g-dev liblz4-dev libzstd-dev` |
| Hyperscan 源码编译 | `libboost-dev ragel` |
| AF_PACKET / AF_XDP 配套 | `libpcap-dev libxdp-dev libbpf-dev` |
| Flow Labeling | `libdpdk-dev`，默认要求安装并构建 |

Python 需要新建虚拟环境且缺少 `ensurepip` 时，另外检查并安装 `python3-venv`。

PF_RING Classic 不属于上述 Ubuntu 软件源自动安装范围。需要该采集后端时，先安装兼容的用户态库，再使用 `-DFLOWSQL_PFRING_ROOT=/path/to/pfring`；内核模块和设备权限按 [NetAdapter 说明](netadapter.md)准备。没有 PF_RING 库时，该 provider 明确返回不可用。构建流程不安装内核模块、不修改网卡或系统网络。

## 构建选项

| 选项 | 默认值 | 行为 |
| --- | --- | --- |
| `FLOWSQL_INSTALL_SYSTEM_DEPS` | `ON` | Ubuntu 24.04 下安装缺失系统包；`OFF` 只检查，缺少必需包就报错 |
| `FLOWSQL_FLOW_LABELING` | `ON` | 必须有 DPDK 并生成插件，适用于默认部署 |
| `FLOWSQL_FLOW_LABELING=AUTO` | 显式选择 | 自动安装开启时准备 DPDK；关闭自动安装时允许缺 DPDK，并省略插件；测试构建不强制依赖该插件目标 |
| `FLOWSQL_FLOW_LABELING=OFF` | 显式选择 | 不要求 DPDK，不生成 Flow Labeling 插件 |
| `BUILD_TESTING` | `ON` | 构建并注册测试；`OFF` 不加入测试目录，仍构建完整的所选产品组件 |

如果已自行管理系统依赖，以下配置只检查系统包，缺失时会报错。

```bash
cmake -B build src -DFLOWSQL_INSTALL_SYSTEM_DEPS=OFF
cmake --build build -j$(nproc)
```

其他 Linux 发行版需手动安装等价依赖并关闭自动安装。显式关闭 Flow Labeling 或使用缺少 DPDK 的 AUTO 构建时，应自行提供不加载该插件的部署配置。

## Python、Arrow 与前端

C++ 使用 **PyArrow 22.0.0** 提供的 Arrow 头文件、`libarrow.so.2200` 和 `libarrow_compute.so.2200`。Python Worker 与 Docker 使用同一个版本，避免构建与运行时 ABI 不一致。

CMake 通过选定的 Python 3.11+ 解释器查找 PyArrow，不依赖固定的 Python 安装路径。若该解释器已满足 `src/python/requirements.txt`，直接复用；否则在主工作区的 `.thirdparts_installed/python-arrow22-<Python版本>/` 建立私有虚拟环境并安装依赖，不向系统 Python 执行 pip install。

前端需要 Node.js 20.19+（20.x）或 22.12+ 和 npm。可用时复用现有工具；否则下载官方 Node 22.14.0 Linux 二进制，按官方 SHA256 清单校验，安装到共享依赖缓存。CMake 使用 `package-lock.json` 执行 `npm ci`，通过 `flowsql_frontend` 目标直接生成 `build/output/static`。前端源文件或 lockfile 改动后，再执行普通构建即可更新资源，无需重新链接 Web 插件。

## 产物与运行

`build/output` 包含 C++ 程序与插件、`static/`、`config/`、Worker 源码 `python/flowsql/` 和 `flowsql-worker` 启动器。构建生成的单进程、多进程配置使用该启动器，选择已经准备好的 Python 环境；原始配置模板保留 `python3 -m flowsql.worker`，供自管 Python 的部署使用。

`./start.sh` 使用默认原生配置，包含独立的探索进程。下列命令改用 [Guardian 多进程配置](framework.md#部署组合)，适合分开运行核心服务的场景。

```bash
cd build/output
LD_LIBRARY_PATH=. ./flowsql --config config/deploy-multi.yaml
```

`flowsql.yml` 仅在目标不存在时初始化，不覆盖已有用户通道配置。原生构建产物会引用构建主机的共享依赖缓存或 Python 环境；跨机器交付可使用基于预构建产物的 [Docker 镜像](versioning.md#核对产物与制作镜像)。
