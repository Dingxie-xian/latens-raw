# FILCamera 单帧管线真机测速

2026-11-23，小米 13（2211133C、Adreno 740、Android 16），主摄 4096 × 3072。测试 App 链接 `modkuai` 的 release AAR。单次 Camera2 拍摄只提交一张 RAW，按传感器时间戳配对图像和元数据，完成 FILCamera 高光重建、镜头阴影校正、RCD、色度降噪和色彩变换，交付线性 RGB32F。下游渲染、JPEG 和写盘在这个计时终点之后。

## 快门实测

每次会话先让取景测光稳定。快门计时从测试 App 调用单帧采集入口开始，到得到可读取的线性 RGB 结束。每条路线单独启动，首张列出，剩余拍摄取中位数。此表使用关闭 Perfetto 录制时的运行数据。分项各自取中位数，因此相加可能和实测总计不同。

| 后端 | 曝光、ISO | 热态样本数 | 快门→RAW | RAW→线性 RGB | 快门→线性 RGB | 热态总耗时范围 | 首张 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| CPU FIL + CPU RCD | 40 ms、2242 | 10 | 272.5 ms | 249.7 ms | **525.1 ms** | 505.0–560.7 ms | 527.8 ms |
| GPU FIL + CPU RCD（AUTO 实际选择） | 40 ms、2242 | 10 | 263.9 ms | 277.5 ms | **533.8 ms** | 519.9–565.0 ms | 649.6 ms |
| GPU FIL + GPU RCD | 20 ms、1601 | 6 | 220.1 ms | 366.4 ms | 587.0 ms | 562.4–647.9 ms | 872.5 ms |

这批现场是无白电平剪切的暗场。GPU RCD 组的实际曝光不同，比较计算后端时以同一张 RAW 的回放为准。镜头阴影校正开启的组都收到了 Camera2 增益表。关闭校正的单独测试拍摄三张，输出报告均为 `DISABLED`。

小米 13 原相机历史五次测量中，快门到处理后全尺寸 YUV 的中位数是 **515.9 ms**，范围 506.1–530.2 ms。新单帧 CPU 和混合路线分别多约 9.3、18.0 ms。两边输出和拍摄条件有区别，个位至十几毫秒的差异只用于判断大致速度量级。此前双帧 CalibRaw 路线的 **约 1.55 秒**由实际双帧采集与成功 HDR 回放相加估算。由旧估算到新实测的差约 1 秒。

- [单帧真拍 CSV](../build/raw-latency/single-fil/live-summary.csv)
- [原相机历史 CSV](../build/raw-latency/rcd/stock/stock-timings.csv)
- [旧双帧对照](../build/raw-latency/rcd/RESULTS.md)

## 同 RAW 回放

三张实拍 RAW 均为 4096 × 3072，提前读入内存。开启镜头阴影校正，统一使用同帧 WB、同一套色度降噪和对应色彩变换。每组丢弃前两次预热，保留七次。普通样本的混合路线复测采用基线、终版、终版、基线的顺序，两个批次合计各十四次。普通样本有 575 个达白电平的感光点，强剪切样本有 2,567,283 个。

| 后端 | 普通 RAW 到线性 RGB | 人像 RAW 到线性 RGB | 强剪切 RAW 到线性 RGB | 普通 RAW 的单次 RCD |
| --- | ---: | ---: | ---: | ---: |
| CPU FIL + CPU RCD | 299.9 ms | 305.0 ms | 410.0 ms | 131.0 ms |
| GPU FIL + CPU RCD | 327.2 ms | 323.6 ms | **341.2 ms** | 126.7 ms |
| GPU FIL + GPU RCD | 433.8 ms | 422.8 ms | 433.7 ms | 171.8 ms |

强剪切时，仅重建阶段的中位数约为 CPU 134.9 ms、Vulkan 46.8 ms。普通及人像样本的重建负载低，CPU 的整段耗时较短。全 GPU 路线的 RCD 和 RGB 读回占用更多时间，随后仍需在 CPU 上完成色度降噪与颜色变换。

普通混合路线的首次 A/B 有一组终版的 CPU 阶段持续偏慢，整组中位数为 692.8 ms。复测在最先执行的批次预热设备，再交换基线与终版的顺序，分别得到终版 324.2、331.4 ms。原始异常数据保留在 `adopted-v2`。

- [逐次回放数据](../build/raw-latency/single-fil/adopted-v2)
- [普通样本混合路线复测](../build/raw-latency/single-fil/normal-recheck)

## 性能改动和一致性

- ARM64 对连续 RAW16 一次解包八个样本，每行按两个 CFA 位点应用黑白电平及增益。复用每行的读写结果做剪切统计，Bayer 缓冲只写一遍。三张实拍的 CPU 前处理从约 21–23 ms 降到 6–7 ms，整个 CPU 路线少约 8–22 ms。非紧邻像素步幅仍可用标量解包。
- 混合路线在设备提供 CPU 可缓存映射时，让 CPU RCD 直接读完成同步的 Bayer，省去约 48 MiB 的中间拷贝。三张样本的传输和准备中位数从约 19–23 ms 变为约 2–3 ms，整段少约 15–31 ms。设备不提供可缓存映射时采用复制路径。GPU 的工作组规格和缓冲区大小由能力检查决定。
- 还试过稀疏写重建缓冲和合并降噪、色彩写回。合用后混合路线的整段中位数增加约 11–24 ms。终版保留性能更好的原调度和分别执行的末端步骤。

Android Profiler 的录制流程采集了两份 Perfetto 时间线。初始化完成后，主要的 CPU 阶段是 RCD 和色度降噪。混合路线原有约 22 ms 的 Bayer 读回拷贝在本设备上已省去。终版的 `Flash FIL Vulkan develop` 包含读取映射的 CPU RCD，应看 `FIL Vulkan submit/wait` 和更细的阶段计时来判断 GPU 时间。

三张实拍 RAW × 三条路线的优化前后最终 RGB 哈希全部相同。真机共验证了 14 组回放夹具，其中四组有 FILCamera 随包的 Bayer 参考，最大绝对差为 6 × 10⁻⁸。夹具覆盖四种 Bayer、奇数尺寸、非零裁切、奇数字节步幅、镜头阴影校正及高光旁路。CPU 和 Vulkan 的 Bayer 最大绝对差约为 1.2 × 10⁻⁶，完整 RGB 在少数敏感位置有更大差异。强剪切样本打开 FIL 后，约 212 万个 Bayer 感光点相对旁路变化超过 10⁻⁵。这个结果验证了重建确实参与处理，三色都剪切的原始细节和实际观感仍需按照片场景评价。

- [基线 Perfetto](../build/raw-latency/single-fil/baseline-live-ok/live.pftrace) · [终版 Perfetto](../build/raw-latency/single-fil/final-profile/live.pftrace)
- [真机逐样本一致性数据](../build/raw-latency/single-fil/final-parity)
- [终版 AAR](../build/outputs/aar/rawpipeline-release.aar) · [上一版双帧 AAR](../build/raw-latency/single-fil/legacy-hdr-reference.aar)

本次验收范围是 `modkuai` 独立模块和测试 App。release 构建与 lint 通过。测速结束后卸载了本轮临时测试包，移除本轮的设备测试文件，并确认设备休眠、屏幕关闭。
