# zeta-runtime

**运行时内核**：零依赖运行时内核：统一值模型与自研 JSON、Fiber 生命周期与逆操作回滚、协效应反应式启停、线程池执行器与显式取消检查点、最小日志门面与 Unicode 宽度表。

> 状态：运行时内核已实现且全量测试通过，待维护者审查后钉版发布首个标签。本仓为独立仓库，由主仓以 Git submodule 钉版引入组装。

## 功能

- 值模型全变体与顺序保持、JSON 解析与序列化、Unicode 宽度表
- Fiber、Effect、协效应启停与逆操作累加器
- 线程池执行器、取消句柄与检查点、最小日志门面

## 非范围

- objects/store、host 加载器、Agent 循环与工具（在下游仓）
- 任何第三方依赖（本仓只用标准库）

## 快速开始

首个标签发布前，下游仓库以下列目标方式接入本仓（接口以首个标签冻结的公共头为准）：

```cmake
find_package(zeta-runtime REQUIRED)
target_link_libraries(your_target PRIVATE zeta_runtime)
```

## 构建与测试

CMake presets 已建立（dev/release/asan/fuzz，均为 Ninja + clang++）：

```bash
cmake --preset dev
cmake --build --preset dev
ctest --preset dev --output-on-failure

# 消毒剂构建（ASan + UBSan）
cmake --preset asan
cmake --build --preset asan
ctest --preset asan --output-on-failure
```

- 跑单个测试：`ctest --preset dev -R <pattern> --output-on-failure`
- 质量门：测试计数棘轮（只增不减、零未登记跳过）、ASan/UBSan 构建常绿。

## 依赖关系

| 关系 | 内容 |
| --- | --- |
| 上游 | 无（叶子仓，仅 C++ 标准库） |
| 下游 | zeta-framework、zeta-security、zeta-agent-framework、zeta-providers 与主仓组装 |
| 第三方 | 无第三方依赖 |

- 第三方只经 Git submodule 按锁定提交引入，禁止 FetchContent 与构建期下载。
- 许可证红线：GPL、LGPL、AGPL、MPL 一律先找替代、无替代则自研。

## 开发

参与开发（含 AI 智能体）先读本仓 `AGENTS.md`：它规定了命令、风格、测试与不可逾越的边界。

## 许可证

MIT，见 `LICENSE`。版权持有人行待确认后定稿。

