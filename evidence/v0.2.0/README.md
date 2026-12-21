# v0.2.0 真机与构建证据

- [最终 A/B](final/) 保存每条件 20 个热态观测、冷帧、参数与整图比对。早期 baseline 文件是代码修改前摸底。
- [融合](fusion/) · [NEON](neon/) · [线程](threads/) · [内存](memory/) 各保留独立对照。memory 样本中保留了 ring 单独版。passive-trial 和 hybrid-recheck 为等待策略实验。
- [连续默认](sustained/) · [混合反向顺序](sustained-reverse/) · [混合被动](sustained-passive/) 记录了帧间无等待的复测。
- [Perfetto 诊断](traces/) 保存独立 trace、逐帧时钟和 SQL 查询结果。诊断期间保留首次初始化与分配子阶段。baseline-simpleperf.txt 记录基线 CPU 采样。v010-pmu.txt 与 v020-pmu.txt 记录硬件计数试验及 affinity 警告。
- [v0.1.0 AAR 实拍](live-v010-verified/) · [v0.2.0 AAR 实拍](live-v020-verified/) · [v0.2.0 诊断实拍](live-audit/) 分别记录实际 Camera2。未带 verified 的 v010/v020 目录是第一次安装因缺少相机授权而退出的记录，正式组已通过专用测试 App 授权重跑。
- [固定输入](fixture-manifest.json) · [接口与包校验](aar-abi.txt) · [整图数值统计](quality-ab.json) · [画质 A/B](quality-ab.png) · [手机收尾状态](device-final-state.txt)。
