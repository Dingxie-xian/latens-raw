# 回放实验版本

ZIP 保存此次测试的 Android ARM64 可执行文件和校验值。测量源代码仓库标签 v0.1.0 可回退，当前版本可用同一 CMake 配置重新构建。APK 使用仓库发布的 AAR，回放可执行文件直接链接同一单帧核心。数据和 Android 测试使用说明见上一级。

| 文件 | 内容 |
|---|---|
| v010 | v0.1.0，固定源代码与本轮通用测量 |
| fusion | v0.1.0 加单帧 Bayer S4 融合 |
| neon | 融合版加 S6 NEON，标量等价对照 |
| ring | NEON 版加 RCD 三行工作区 |
| memory | 环形行版加网格 ping-pong 缓冲复用 |
| threads | 内存版加线程控制，6 路观察用构建 |
| four | 最终组合主线，4 路上限 |
| serial | 同处理路径，禁用 OpenMP |

benchmark-variants.zip SHA-256 c632b007606f038931b1c4d8d5cfa8687785b018b5f22b27cf9b8b50e4055670
