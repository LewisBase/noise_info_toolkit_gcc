# 维护与发布

## 两个仓库的约定

本次统一到 v4.0.0。仓库内版本为 X.Y.Z，Git 标签加 v。改变计算定义、单位或兼容性时升级主版本，向后兼容的功能升级次版本，修复升级补丁版本。配套版本共同验收，各仓库分别留存提交号、产物与发布说明。后续单端紧急修复可独立递增补丁号，在发布说明写明已验证的对应版本。

- 使用短分支和 PR 合到 main。建议启用 main 的合并前测试、禁止强推和删除，并为 v* 标签限制创建人和修改权限。个人维护可允许零名额外审批者。规则需要在 GitHub 单独配置。
- 每次候选更新 RELEASE_NOTES.md，首行必须是井号、空格和 vX.Y.Z。填写算法变化、升级影响、兼容版本和回退方法。两端都支持 python tools/release_version.py，返回稳定版版本号或失败。
- 两库放在同一父目录，在 Python 仓库执行 python tools/check_pair.py。传 --cpp 可指定 C++ 目录。合并后在干净副本执行 python tools/check_pair.py --ready，记录两个提交号。此命令只读本地 Git 状态，正式打标前还应核对远端标签。
- PR 和 main 推送运行自动测试。来自本仓库 release/ 分支的 PR 通过测试后还会打包。在该次 Actions 运行的 Artifacts 区域下载候选文件。PR 的构建使用临时合并提交，正式附件以标签构建为准。手动运行 Actions 的 workflow_dispatch 会测试、打包并保存产物，适合发布前演练。手动运行不会建立标签或 Release。正式标签必须与源码版本一致且提交可由 main 追溯。
- 确认两个提交都通过验收后，在两个仓库各自创建同名的带注释标签。推送 v* 才会触发草稿步骤。只有该步骤有 contents 写权限，使用仓库自带的 GITHUB_TOKEN。若允许的 Actions 或工作流权限受组织限制，先由维护者审查设置。
- 两份草稿齐备后分别核对 BUILD.txt、提交、标签及 SHA256SUMS.txt，用草稿附件复验。草稿中加入对方版本和链接。验收通过后人工将两份草稿发布为正式版，关闭 Pre-release。GitHub 无法跨仓原子发布，任一端失败时先保留两份草稿。
- 构建故障可在同一提交上重跑失败任务。若代码或元数据需变更，使用新提交和新版本，保留已发布标签与原产物。出现严重问题时暂停分发、标注影响、恢复上一套已验收产物，再用新补丁版本发布修复。

## C++ SDK

版本由 CMakeLists.txt 的 project VERSION 提供。构建时生成 noise_version.hpp。维护者需使用 Python 3 运行版本核对，库自身只要求 C++17。工作流 Noise SDK 执行 Debug、Release、长时稳定性、主机嵌入式宏配置和安装后链接测试。

~~~bash
python3 tools/release_version.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
./build/test_streaming_metrics --long
cmake --install build --prefix sdk
c++ -std=c++17 -Isdk/include tests/sdk_smoke.cpp sdk/lib/libnoise_toolkit.a -pthread -o smoke
./smoke "$(python3 tools/release_version.py)"
~~~

再用独立构建目录执行 Debug 测试。附件含源码和 Linux x86_64 GCC 静态库、头文件、编译器记录及示例。其他 ABI 使用源码重新构建。

## 设备验收与回退

1. 在实际 nRF54 工程用目标 SDK 重新编译。记录工具链、优化参数、FPU、链接映射、最大调用栈、RAM、Flash 和 10 ms 回调最坏用时。主机上的 NOISE_EMBEDDED_BUILD 检查无法代替这一步。
2. 用同一份校准输入比对主机、设备和 Python 的九个中心频率、突发声、静音尾部、采集中断和换通道结果。明确采样率、预热区间、频带定义和允许误差，保留设备实测记录。无有效输入时不能把默认字段当作测量。
3. 用上一套固件和配置做恢复演练。回退后保留算法版本分界，跨版本的历史最大值需分开报告。仅在整机检定通过后对外声明仪器等级。
