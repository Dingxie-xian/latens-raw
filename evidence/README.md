# 单帧管线实测记录

实测日期为 2026-11-23，设备为小米 13，主摄 RAW 分辨率为 4096 × 3072。测试 App 使用本快照 `artifacts/` 中的 release AAR。计时从已稳定测光后的单帧采集调用开始，到线性 RGB 可读为止。

| 路线 | 曝光、ISO | 热态样本数 | 快门到 RAW 中位数 | RAW 到线性 RGB 中位数 | 快门到线性 RGB 中位数 |
| --- | --- | ---: | ---: | ---: | ---: |
| CPU 前处理、FIL 和 RCD | 40 ms、2242 | 10 | 272.5 ms | 249.7 ms | 525.1 ms |
| Vulkan 前处理、FIL，加 CPU RCD | 40 ms、2242 | 10 | 263.9 ms | 277.5 ms | 533.8 ms |
| Vulkan 前处理、FIL 和 RCD | 20 ms、1601 | 6 | 220.1 ms | 366.4 ms | 587.0 ms |

各分项分别取中位数，相加可能与总时间的中位数不同。GPU RCD 那组实际曝光不同，处理路线的同输入比较应查阅同 RAW 回放数据。

同一部手机以前五次原相机拍摄从快门到处理后全尺寸 YUV 的中位数为 515.9 ms。旧 CalibRaw 双帧方案约 1.55 秒来自实拍采集时间与成功的双帧回放时间相加。三者拍摄条件或输出边界不同，适合比较大致量级。

| 数据 | 文件 |
| --- | --- |
| 单帧真拍分组汇总 | [live-summary.csv](live-summary.csv) |
| 单帧真拍逐次日志 | [live/](live/) |
| 原相机五次历史数据 | [stock-timings.csv](stock-timings.csv) |
| 旧 RCD 和双帧方案报告 | [legacy-rcd-results.md](legacy-rcd-results.md) |
| 三组 RAW 优化前后统计 | [adopted-ab-summary.csv](adopted-ab-summary.csv) |
| 逐次回放数据 | [adopted-v2/](adopted-v2/) |
| 普通样本交叉顺序复测 | [normal-recheck/](normal-recheck/) |
| 真机逐样本一致性结果 | [final-parity/](final-parity/) |
| 原始和终版性能轨迹阶段汇总 | [stages/](stages/) |

三张实拍 RAW 在各自后端上做优化前后比较，最终 RGB 哈希一致。14 组回放夹具覆盖多种 CFA、裁切、步幅和高光情况。上述验证支持功能和数值一致性判断，实际高光观感需要使用更多照片评价。

更完整的测试背景见源码快照中的 [原始测速报告](../source/docs/FILCamera-单帧管线真机测速.md)。原报告中使用了原工程下的相对路径，完整 Perfetto 轨迹与实拍 RAW 留在原工程测试目录 `E:\flash\modkuai\build\raw-latency\single-fil` 和原样本位置。
