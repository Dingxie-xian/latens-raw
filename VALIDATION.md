# v0.2.0 交付验收

| 项目 | 验证 |
|---|---|
| 独立 Android 构建 | JDK 21、SDK 36、NDK 28.2.13676358、CMake 3.22.1，`assembleRelease assembleDebugAndroidTest lintRelease` 成功。Lint 0 个错误，1 个 ChromeOS x86_64 覆盖提示，交付 ABI 为 ARM64。 |
| 发布 AAR | 726,484 B，SHA-256 `78d695e69f8e2eeba2d6ef6a8b3c44576e2e6ab118d780944cb99cd13f0f9f92`。[导出和包对照](evidence/v0.2.0/aar-abi.txt) |
| JNI/C 与 Kotlin 接口 | 18 个 ELF 定义导出、动态依赖集合，以及 AAR 除原生库外的全部条目均与原始 v0.1.0 精确匹配。`classes.jar` SHA-256 `26763901471f02f0a9dc18263832a049c0e5df2bcf08f436bf8d4e7f61bf5187`。 |
| 可选串行构建 | 独立 Gradle `assembleRelease -PrawPipelineOpenMp=OFF` 成功，Kotlin API 和公共 JNI 保持兼容。省去编译器内部 OpenMP 归约锁符号。两份 12 MP RAW 通过串行与四路的逐位对照。[可选 AAR 检查](evidence/v0.2.0/serial-aar-abi.txt) · [串行数值](evidence/v0.2.0/serial-parity/parity.csv) |
| 真机 AAR | 同一独立 Camera2 测试 APK 分别链接 v0.1.0 原始 AAR 和 v0.2.0 发布 AAR。小米 13 各拍 8 张，RAW 和元数据的传感器时间戳匹配，浮点行读取及有限性检查通过。[v0.1.0](evidence/v0.2.0/live-v010-verified/frames.csv) · [v0.2.0](evidence/v0.2.0/live-v020-verified/frames.csv) |
| 同输入输出及回归 | 三个真实 12 MP RAW、15 个合成 RAW，以及 LSC／FIL 的独立关闭测试，共 72 对三路径比对，全图逐位一致。标量／NEON 特殊值与旧接口原生回归通过。[画质与验证](reports/画质与数值验证.md) |
| 设备范围 | 物理验证在小米 13／Android 16，公用 Android 能力查询和 CPU 回退保留。其余手机的数据需要各自验证。 |
| 回退 | 原目录与原始 AAR 在 Git 标签 `v0.1.0`，提交 `eb767dee2d94f56c4d9f78c60c1ed79398091df4`。本版本使用独立工作树，两个版本可同时取用。 |

[优化实验版本归档](artifacts/benchmark-variants.zip) · [构建与使用](README.md) · [总报告](REPORT.md)

源码清单逐项核对 169 文件，两版构建生成的 14 个 Vulkan SPIR-V 文件逐字节相同。[源代码清单](source/SOURCE_MANIFEST.json) · [真机收尾验证](evidence/v0.2.0/device-final-state.txt)
