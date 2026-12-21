# BurstMerge Android Native Core 第二阶段验收

2026-11-21 · Android ARM64，minSdk 29，NDK r28c，C++17。BurstMerge 固定到 `1f845f972b88b35b91333b5de364ff25e9de9600`。本阶段沿用第一阶段审计的 Camera2 内存入口和 CPU 处理方案。最终显影默认使用项目现有的 RCD。

## 三个里程碑

| 里程碑 | 实现 | 通过的检查 |
| --- | --- | --- |
| 2A | 复用 `Camera2RawInput` 的时间戳、图像裁切和动态黑白电平。JNI 以 DirectByteBuffer 当前 position 和 limit 借用字节。C++ 按步幅读取最后一个有效像素并直接写入四位置浮点布局。 | Windows NDK 编译 API 29 ARM64，桌面与小米 13 执行 stride、裁切相位、不同白电平、逐位置黑电平、奇数尺寸、截断输入和输入只读测试。 |
| 2B | 实际快门比例映射到短曝光。保留 Standard 金字塔 + `RefineTileField`，原有 `WarpAligned` 与 `SpatialMerge` 权重，融合在 Bayer 四位置上进行。 | 同尺度上游流程数值对照，合成裁切和局部运动测试，实拍静态、手部局部运动回放，ARM64 优化前后同输入逐值比较。Linux AddressSanitizer 和 UBSan 测试通过。 |
| 2C | `RawPipeline.mergeBayer()` 返回独立持有的 Float32 Bayer。`processBurstMerge()` 对融合后的一张 Bayer 应用参考帧镜头增益并调用一次 CPU RCD。`process()` 保留 CalibRaw RGB 路径，同样默认用 RCD。 | 小米 13 上安装测试 APK，实际拍摄 Camera2 RAW_SENSOR 双帧并走完 JNI、RCD、色度降噪和线性 RGB。验证调换输入顺序、关闭相机后读取 Bayer、重复关闭结果，以及使用关闭对象时报错。 |

生产接口只在同步调用期间借用输入。待融合 Bayer 是原生堆上的独立结果，按行复制由调用方选择。`processBurstMerge()` 在原生侧直接交给 RCD，JNI 只传递缓冲区视图、元数据和句柄。独立 `burstmerge_core` 为静态库。接入现有 AAR 的 `librawpipeline.so` 同时包含原来供 CalibRaw 使用的 Vulkan 路径，BurstMerge 的核心构建和运行使用 CPU。Dense 源码编入核心，Frequency 相关源码保留并排除在本阶段构建之外。文件级记录见 [上游来源](../vendor/burstmerge/UPSTREAM.md)。

## 对照方法和数值结果

计算在共同的参考码值尺度 `R` 进行，`R = 短曝光白电平 − 四位置平均黑电平`。每帧位置 `p` 的输入为 `R × (DN − 黑电平[p]) / (白电平 − 黑电平[p]) × 短曝光时间 / 该帧曝光时间`。保留扣黑后的负值。输出除以 `R`，标称白为 1，可保留大于 1 的值。两帧比较前仍调用上游 Bayer 高光恢复。镜头增益在融合后使用短曝光的增益表。

Camera2 噪声系数按裁切后的四位置重排，用 `Sx + O` 表示归一化方差，长曝光方差乘曝光倍率平方转回参考曝光。将两帧约 5×5 均值差的噪声估计作为原 Spatial 标量噪声地板的补充，保留上游上限和权重公式。缺有效系数时使用上游图像估计。`0.98` 近白门在传感器域形成四位置标志，标志和数据使用同一组 warp 采样足迹。有效比较权重为零的格点保留短曝光。对于明确传入的包围曝光，使用实际曝光倍率加权，覆盖上游默认 1.4 倍门以下的窄包围。 [AOSP Camera2 噪声定义](https://android.googlesource.com/platform/system/media/+/fdb1e5fa21fa1fa03ec2e4551e4015078e7d1fd4/camera/docs/metadata_definitions.xml)

| 输入 | 验证结果 |
| --- | --- |
| 384×320 静态高反差，4 个不同黑电平、变化白电平和行步幅，同场景包含亮源和暗部 | 短帧 6 ms，长帧 12 ms，ISO 800。全局位移 `(0,0)`。长帧有 900 个 CFA 格点被裁切，亮区中心输出保持约 0.78，暗区约 0.004。样本范围 `[0.0040244, 0.816372]`。给定噪声先验后，噪声地板从 `36.4765` 调到 `39.9868` 参考码值以内，仍受上游 `52` 的上限约束。 |
| 合成配准足迹中的部分裁切 | 同一位置的截断长帧数值在插值后低于原估计阈值。旧裁切门输出 `255.124` 码值，传递传感器裁切标志后输出为参考帧 `220`。 |
| 合成轻微全局移动和局部移动物体 | 全局 `(2,−1)` 个 CFA 格点，15 个 tile 的位移与全局不同。移动区域测试点参考为 `0.223475`，Spatial 输出 `0.250551`，普通曝光加权平均为 `0.354492`。 |
| 奇数尺寸的 5×3 Bayer 和整张长曝光裁切 | 长帧参与格点数为 0。原有 15 个位置按原 CFA 恢复，验证扣黑后的负值、大于 1 的输入和末行有效像素。另有像素步幅为 2 和 3、行步幅为 9 和 17 的入口测试。 |
| 同标定下的上游对照 | 测试通过上游函数按原顺序拆 CFA、归一、配准、warp、Spatial、重组。统一黑白电平，关闭额外高光恢复和传感器足迹，两条路径最大绝对差 `5.96×10⁻⁸`。此对照直接测原算法入口，未运行桌面 DNG CLI。 |
| 小米 13 已有静态实拍 DNG，同一 RAW16 转储在桌面和 ARM64 回放 | 4096×3072，ISO 800，长/短 10.273/6.324 ms。全局 `(0,0)`，tile 范围 X `−7..9`，Y `−9..5`，64×48。长/短饱和样本 `575/0`，拒绝 404 个裁切格点和 3968 个越界格点。Bayer 范围 `[−0.003128,0.936388]`，两端最大绝对差 `5.66×10⁻⁷`。 |
| 小米 13 已有手部局部移动 DNG | 4096×3072，ISO 130，长/短 10.000/6.156 ms。全局 `(0,0)`，tile 范围 X `−7..6`，Y `−5..7`。无饱和，拒绝 2048 个越界格点。Bayer 范围 `[−0.001043,0.251493]`，两端最大绝对差 `8.94×10⁻⁸`。 |

所有位移用 CFA 格点表示，1 格点对应 2 个传感器像素。实拍静态样本取 `STATIC_OIS_ON_20261115_145312_435`，局部运动取 `DYNAMIC_OIS_ON_20261115_151952_440`，均取现有 0 EV 和 −0.7 EV 的源帧。实拍照的 RAW 输入取自用户已有采集文件。测试脚本以只读方式解析 DNG，融合始终处理 RAW16 与 Bayer float。两次运行的 Float32 数据可在本机 `build/burstmerge-replays` 中按同一尺寸逐值比较。

## 真机时间和内存

小米 13（2211133C，Android 16），4096×3072，4 个 OpenMP 线程。下表为 Release 原生测试程序从内存 RAW16 到合成 Float Bayer 的时间。每项执行 5 次，舍弃各组首次，取 4 次中位数。RSS 高水位包含两帧输入、工作内存和测试进程运行时。

| 测试 | RAW 解码/归一 | 高光 | 配准 | Warp | 噪声估计 | Spatial | 重组 | 总耗时中位数 | 峰值 RSS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 静态，优化前 | 37.5 ms | 5.3 ms | 171.4 ms | 40.3 ms | 114.0 ms | 175.1 ms | 42.7 ms | 586.4 ms | 297.2 MiB |
| 静态，优化后，同轮 | 41.2 ms | 5.1 ms | 149.6 ms | 36.3 ms | 26.8 ms | 68.6 ms | 38.1 ms | 366.8 ms | 249.2 MiB |
| 局部运动，优化后，复测 | 41.8 ms | 5.1 ms | 157.1 ms | 37.8 ms | 30.0 ms | 73.9 ms | 40.2 ms | 386.7 ms | 249.1 MiB |

优化复用已经计算的参考帧 blur，省去多通道不读的 guide，融合完成后复用参考帧存储。ARM64 NEON 对四个位置并行做相同的 5×5 box blur，保留累加顺序和边界钳位。完整静态实拍回放中 ARM64 优化前后 12,582,912 个 Float 样本逐值相同。Simpleperf 的两次独立采样各为 3636 和 7084 个样本，BoxBlur 从约 36.4% CPU 样本降到 4.2%，后续热点主要在 OpenMP 等待和 tile 匹配。设备上还观察到融合后同一静态或运动 RAW 的时间明显波动，个别组达到约 1.48 秒。表中数值对应所列各次采样，并用于确立低延迟时的基线。

现场 Camera2 的同一对 RAW 使用 40.000/24.623 ms、ISO 2242、BGGR、行步幅 8192、像素步幅 2。交替运行两条 CPU RCD 路径，各执行 4 次，舍弃首次得到 **BurstMerge + 一次 RCD 635.7 ms** 和 **CalibRaw + 两次 RCD 786.6 ms**。测量从回调收到两帧到线性 RGB，采集在此之前另约 0.30 秒。BurstMerge 在这三次中的镜头校正加 RCD 中位数为 130.4 ms，色度降噪加颜色变换为 112.1 ms。新旧路径的 RGB 以各自的短、长参考曝光为输出基准。

同一暗场、相同曝光设置下分别启动独立测试进程，每条路径各拍一组并处理两次。进程峰值 RSS 为 BurstMerge + RCD **467.9 MiB**（479124 KiB），CalibRaw + RCD **585.2 MiB**（599212 KiB）。取 `/proc/self/status` 的 `VmHWM`，包含测试 APK 和 Camera2 进程内缓冲。该数据与独立 Release 核心的峰值分开统计。 [BurstMerge 单进程日志](../build/burstmerge-replays/rcd-burst-memory-log.txt)

现场相机朝向很暗。两帧均无饱和，最终 Bayer 最大约 0.032。Standard 输出全局位移 `(32,−136)` 个格点，其他现场拍摄得到不同的较大位移。旧 CalibRaw 报告重叠不足并回退到参考帧。这组现场测试证明相机输入、所有权和输出链路可用，其配准结果需要用更充分的低照度样本确认。合成样本和已存实拍对照验证了裁切与局部运动能力。对强运动、人像大面积遮挡、极暗低纹理及其他机型的画质结论仍需补充实拍。

## 重现

- ARM64 AAR 用 `./gradlew.bat assembleRelease`。本地生成 `build/outputs/aar/rawpipeline-release.aar`。原生测试用 `src/test/cpp/CMakeLists.txt`，设 NDK CMake toolchain、`ANDROID_ABI=arm64-v8a`、`ANDROID_PLATFORM=29`、`ANDROID_STL=c++_static`、`CMAKE_BUILD_TYPE=Release`，构建 `raw_input_test` 和 `burstmerge_test`。推到手机的 `/data/local/tmp` 后赋执行权限运行。桌面 Linux 或 WSL 上直接配置同一测试目录并运行 `ctest`。
- 实拍回放先运行 `python src/test/cpp/prepare_dng_replay.py <0EV.dng> <-0.7EV.dng> <目录>`，再运行 `burstmerge_test <目录> 5 4 <输出.f32>`。本机保留 [Native 日志](../build/burstmerge-replays/arm64.txt)、[复测日志](../build/burstmerge-replays/arm64-awake.txt)、[桌面对照](../build/burstmerge-replays/desktop.txt)、[优化前采样](../build/burstmerge-replays/initial-simpleperf.txt) 和 [优化后采样](../build/burstmerge-replays/final-simpleperf.txt)。
- 真机现场跑 `./gradlew.bat assembleDebugAndroidTest`，安装 `build/outputs/apk/androidTest/debug/rawpipeline-debug-androidTest.apk`，授权测试包 `app.flash.rawpipeline.test` 的 CAMERA。先启动 `adb shell am instrument -w -e runs 4 -e checkBayer false app.flash.rawpipeline.test/app.flash.rawpipeline.BurstMergeInstrumentation`，再从另一个终端运行 `adb shell am start -n app.flash.rawpipeline.test/app.flash.rawpipeline.BurstSmokeActivity`。测试使用前台 Activity 以满足 Camera2 的相机访问条件。用 `adb logcat -d -s BurstMergeSmoke` 查看 [现场 RCD 日志](../build/burstmerge-replays/rcd-live.txt)。传 `-e mode burst` 或 `-e mode calib` 可单独测进程峰值，`-e checkBayer true` 测试相机关闭后的读写和释放。
- [第三方来源和对应源码归档说明](../THIRD_PARTY_LICENSES.md) 记录本阶段发行所需的许可证、固定版本和构建输入。
