# RCD 与 AMaZE 小米 13 实测

## 当前构建

RCD 可以通过 `RawPipelineOptions(demosaic = RawDemosaic.RCD)` 选择。CPU RCD 使用 librtprocess 的算法，按图块直接写入交错 RGB32F。Vulkan RCD 用 16 × 16 输出块和 10 像素重叠邻域，中间数据只留在工作组共享内存，每条输出行带调度一次，直接写入 RGB32F。当前分带基于设备报告的缓冲区范围，RAW16 前处理与 RCD 共用一帧 GPU 提交。

小米 13 的 RCD Vulkan 输出在原生 128 MiB / 两行带与模拟 60 MiB / 三行带、四个存储描述符两种条件下逐位一致。模拟 1 MiB 上限时 AUTO 回退至 CPU RCD。此项是同设备能力模拟。

另测 32 × 16 输出块。设备支持两种块，单帧 GPU 时间中位数为 16 × 16 的 197.3 ms 和 32 × 16 的 268.9 ms。两帧的输出哈希一致。尽管较宽的块减少了邻域复算，它仍增加了每组共享内存，耗时上升的确切原因需要 GPU 硬件计数器。发布构建采用 16 × 16。

## 完整 HDR 回放

记录来源为 4096 × 3072 的两组 0 EV / −0.7 EV 实拍 RAW（静态、轻动），在同一部小米 13 上交叉执行每组每个配置 4 次初始化后的测试。DNG 预先装入内存，保持同一组黑白电平和镜头增益。HDR、降噪、白平衡与色变均计入。三种后端的两种算法均使用了两张曝光。单帧 CPU 值计入去马赛克函数写出 RGB 所需时间，单帧 Vulkan 值来自 GPU 时间戳，GPU 输出读回计入整段时间。

| 后端 | AMaZE 单帧 | RCD 单帧 | AMaZE 双帧到线性 RGB | RCD 双帧到线性 RGB | RCD 估算触发到线性 RGB |
| --- | ---: | ---: | ---: | ---: | ---: |
| CPU | 485–499 ms | 127–132 ms | 2.03–2.07 s | 1.31 s | 1.61–1.62 s |
| Vulkan 前处理 + CPU 去马赛克 | 491–508 ms | 132–137 ms | 1.95–1.99 s | 1.24 s | 1.55 s |
| Vulkan 前处理 + Vulkan 去马赛克 | 737–746 ms | 187–201 ms | 2.58–2.62 s | 1.50–1.52 s | 1.81–1.82 s |

触发到输出估算为完整 HDR 回放中位数加实际采集时间 307.74 ms，后者来自 12 张相机试拍。当前暗场实拍都返回 HDR 状态 `INSUFFICIENT_OVERLAP`，只保留 0 EV。混合 RCD 路线在这个实拍分支从触发到输出为 753–781 ms，不能作为成功融合时间。两种测试的分辨率相同，曝光、光照和实际捕获帧有区别。

RCD 双帧回放的 HDR 阶段约 0.74–0.76 秒，约占最快混合路线的六成。全 Vulkan RCD 每帧还包含约 73 ms 的浮点 RGB 读回。两组曝光的饱和标记分别与全 CPU 路线逐值一致。CPU 与 Vulkan RCD 在画面内部 RGB 的平均绝对误差为约 6 × 10⁻⁹ 到 3 × 10⁻⁸，个别数值的最大差异约 0.0078。两组回放用于性能和数值验证，画质取舍还需要在更广泛样片上评估。

## 小米原相机

同一部手机 5 张普通拍照，1.0× 主摄，暗场和已稳定预览。EXIF ISO 12800、1/14 秒。主测量界点是原相机应用收到 4096 × 3072 的最终 MIVI2 YUV，此时厂商处理已完成但还未开始最终 JPEG 编码。单独的白平衡、色彩矩阵和线性 RGB 没有可观测事件。原相机处理包含预先取得的传感器帧。新管线按请求采两张 RAW 并输出线性 RGB32F，因此两路计时只按进入各自编码或后续引擎之前做近似对照。

| 实测事件 | 中位数 | 最小至最大 |
| --- | ---: | ---: |
| App 拍照事件至全尺寸 YUV | 515.9 ms | 506.1–530.2 ms |
| Camera2 `onCaptureStarted` 至全尺寸 YUV | 451.9 ms | 436.3–466.9 ms |
| HAL MFSR 预滤开始至 HAL 全尺寸 YUV | 276.7 ms | 274.4–333.5 ms |
| App 拍照事件至 JPEG 编码前应用 RGB | 615.0 ms | 602.7–617.5 ms |

## 复核文件

- `replay-timings.csv`、`static.txt`、`dynamic.txt` 保存同轮回放结果。`analyze_results.py` 按场景和配置复算中位数，并验证每组四次结果均成功融合。
- `live/run2/live.pftrace` 包含 12 次 `Flash Camera2 bracket` 和 `Flash linear output <算法>/<后端>` 标记。`analyze_results.py` 按 Atrace cookie 匹配异步采集标记，按工作线程匹配显影区间，并与 `live-log.txt` 核对，最大差异 0.341 ms。复算结果在 `live/run2/trace-timings.csv`。
- `stock/stock-1x.pftrace`、`stock/stock-evidence-trace.tsv`、`stock/stock-evidence-logcat.txt` 与 `stock/analyze_stock.py` 可复核原相机的五次实际时延。MFSR 轨迹与 HAL 自报耗时每张相差不足 1 ms。
- `wide/tile-16.txt`、`wide/tile-32.txt` 和 `wide/parity-*.txt` 记录 Vulkan 图块对照。`portability.txt` 记录设备上限模拟。



另用已安装的 Perfetto v59.1 Trace Processor 独立查询两份跟踪。`live/run2/trace-summary.sql` 与 `stock/latency-markers.sql` 的结果各自存为 `perfetto-slices.csv`，可查看 Camera2 采集、显影区间和同一 HAL 请求的 MFSR 输出事件。
