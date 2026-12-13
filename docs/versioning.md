# 产品版本与镜像

主程序、插件、Worker 和前端共用根目录的 [VERSION](../VERSION)。版本号说明产品版本，`revision` 和 `dirty` 帮助判断运行中的组件是否来自同一份源码。下文以 `0.5.0` 为例，实际版本以构建产物为准。

## 版本标识

`VERSION` 使用不含 `v` 的 `MAJOR.MINOR.PATCH`，支持 `-dev.N`、`-alpha.N`、`-beta.N`、`-rc.N` 后缀。Python 分发包按 PEP 440 表示预发布版本，例如 `0.5.0-rc.1` 对应 `0.5.0rc1`。运行时保留产品版本原文。

## 查询版本

[完成构建](building.md)后可离线查询主程序与 Worker，或在已运行的 Web 服务上读取版本信息。

```bash
build/output/flowsql --version
build/output/flowsql-worker --version
curl http://127.0.0.1:8081/api/version
```

Web 接口返回当前 Web 插件的身份，示例如下。

```json
{"version":"0.5.0","revision":"0123456789abcdef0123456789abcdef01234567","dirty":false}
```

`revision` 是构建时完整的 Git 提交号，`dirty` 标记是否含有未提交改动。源码包缺少 Git 元数据时两者为 `null`。前端页面显示静态资源自身的版本，仅凭页面版本无法判断所有服务是否一致。

## 核对产物与制作镜像

`build/output/build-info.json` 记录交付目录的构建信息。`artifacts` 核对清单与实际程序、共享库、Worker 和前端。`image` 使用预构建产物制作本地镜像，镜像标签包含产品版本和提交号。下例用同一镜像启动基础 Compose 服务。

```bash
python3 tools/release.py artifacts
python3 tools/release.py image --tag flowsql:0.5.0
FLOWSQL_IMAGE=flowsql:0.5.0 docker compose up -d
```

`FLOWSQL_IMAGE` 默认是 `flowsql:latest`。标签只负责选择镜像，不改变其中的版本。需要数据库或数据探索时可组合[数据库配置](../docker-compose.databases.yml)或[探索配置](../docker-compose.exploration.yml)。镜像不包含数据卷中的通道、上传文件、算子和 Kafka 状态。

## 发布校验

`python3 tools/release.py verify --version 0.5.0` 只读核对指定版本、`VERSION`、当前提交的 `v0.5.0` 标签和实际产物。源码有未提交改动、身份未知、标签缺失或产物版本不一致时会失败。校验不会创建标签、推送镜像或修改产物。
