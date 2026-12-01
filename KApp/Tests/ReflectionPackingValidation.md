# Reflection data packing

验证结果为离线夹具运行的归档；夹具源码、工程文件与测试 Shader 已从生产提交移除。归档源码与日志保存在本地 `.codex-diagnostics/`，以下测试说明描述当时的验证过程。

当前第三阶段的生产 ABI、重建规则与验证见 [ReflectionDataEliminationValidation.md](ReflectionDataEliminationValidation.md)。本文保留第一阶段归档；下述旧 stride、图像编码和性能数据不代表当前生产布局。

基线：`cbaa2e019840fc6b7b3cd61d88014de170e52245`。本次只调整反射中间数据的存储表示；保留原有采样密度、Pass 顺序、BRDF/PDF、Ray Reuse 和降噪参数。

当前资源生命周期与分批实现见 [ReflectionResourceLifetimeValidation.md](ReflectionResourceLifetimeValidation.md)。本报告性能与原始回归结果为第一阶段归档。

## ABI 与编码

生产布局固定为 Ray 32 B、Sample 32 B、Intersection 24 B。保留原有四参数 Init，不提供额外压缩配置、启停开关、生产 baseline 或 FP32 bypass。SSBO 直接声明 Packed 类型；逻辑局部结构体保留在 `reflection_common.h`，存储边界统一调用 `reflection_packing.h`。

| 资源 | 默认 stride / 格式 | 成员 offset |
|---|---|---|
| Ray | 32 B | origin 0、pdf 12、Oct direction 16、cone 20、pixelIndex 24、flags 28 |
| Sample | 32 B | hitPosition 0、hitT 12、half Li.rg 16、half Li.b/confidence 20、Oct hitNormal 24、state 28 |
| Intersection | 24 B | instance 0、geometry 4、primitive 8、flags 12、UNORM16×2 barycentrics 16、hitT 20 |
| ResolvedHitInfo | R32_UINT，4 B | HitT 0–15、roughness 16–27、surface hit 28、backend 29–30、旧路径虚像分类 31 |

- Oct 编码覆盖整个球面；`0x80008000u` 专用于零或非法向量，解码先识别 sentinel 并返回零向量。项目现有 voxel 法线工具是 RGB 映射，不能直接复用于该表示。
- Li 编码使用 GLSL `packHalf2x16`：逐通道将 NaN/Inf、负值归零，有限超范围值饱和到 65504；confidence 限制为有限的 `[0,1]`。position、hitT、pdf、cone、ID 与 state 保持 FP32 / uint。
- 有效 Ray 的范围从一份帧参数上传到所有消费者；无效 Ray 解码后范围为零。RayGen 和 SSR/RTR 共用已编码的方向，不重采样 fallback。
- 重心坐标独立量化后，若 u+v>1 则归一化。
- HitInfo 的 bit31 保存旧 FP16 存储后 `roughness < 0.40` 的结果。使用正 half 位模式与 `0x3667u` 比较，避免驱动将 pack/unpack 浮点往返折叠。清空记录仍写全零。
- 设备能力查询检查 R32_UINT 在 optimal tiling 下实际 storage/sampled/transfer usage 的支持，不要求线性过滤；不支持时资源与三个消费者统一回退 RGBA16F。

| UBO | 字节数 | rayRange offset |
|---|---:|---:|
| RayGenParams | 48 | 32 |
| SSRParams | 48 | 32 |
| RTTraceParams | 48 | 16 |
| RTShadeParams | 96 | 64 |
| ReuseParams | 64 | 48 |

第二阶段在 Trace/Shade 末尾增加 16 B batchInfo（第一阶段分别为 32/80 B），CompactParams 由 16 B 增至 32 B；新布局及当前 30 个 shader 变体验证见生命周期报告。

原有 `Diagnostics` 保持 32 B。新增独立 16 B `PackingDiagnostics`，统计编码输入中的非有限 Li、负 Li、有限 FP16 溢出和非法 hit normal；每次 RayGen 清零，仅在现有 CollectDiagnostics 开启时记录原子计数。写入绑定为 RayGen 7、SSR 8、RTShade 20。

## 验证与重现

在 VS2019/v142、Vulkan SDK 环境中运行。Python 数值/图像分析需要 `numpy`、`Pillow`；shader 检查使用已有 DOF 测试的 binding 生成器和 SPIR-V 指令解析器。


- 固定布局检查两种设备图像格式（R32_UINT 与自动 RGBA16F 兼容路径），编译 18 个生产 shader 和 4 个夹具 shader，运行 spirv-val，检查具体 ArrayStride、成员 Offset、整数图像格式和 UBO offset。
- 固定压缩布局执行 65,536 个 GPU 记录，编码/解码分成两次 dispatch，经过实际 SSBO 存储；覆盖球面/零向量/NaN/Inf、FP16 边界、三角形顶点/边界、全部 256 档 GBuffer roughness、uint ID/state 和非 rayIndex 的 pixelIndex。
- GPU 集成使用合成 GBuffer、实际 cube TLAS/GPUScene、已有 HDR 环境和全部生产 reflection Pass。覆盖 SSR/RTR/Hybrid/Disabled、debug 0–6、Reuse 1/9、À-Trous 0/1/5、奇数尺寸、RayRatio 0.5、全/半尺寸 resolve、模式切换和 Resize/history reset。
- 相机平移序列保存 32 帧中的八组 HDR 读回；存在此前归档的压缩读回时自动比较。独立夹具不推进渲染器帧号，以维持已发布的 GPUScene buffer tickets。
- 性能使用独立的 Release 非验证层运行，预热 12 帧后统计 31 帧的中位数与 p95，按现有 debug marker 采集各 Pass timestamp。
- 内存同时记录逻辑容量、VkMemoryRequirements 总和，以及现有 heap allocator 的 live/reserved 和 device-local live/reserved 峰值。只读统计不改变分配策略；夹具在计时外清理空闲页以比较干净的 reservation。

当前结果位于 `.codex-diagnostics/reflection-packing/fixed/`，包含 `shaders/abi.json`、各构建的 `verification.json`、`passes.csv`、Vulkan 日志、RGBA16F/HitInfo 读回、PNG 和 GIF。脚本运行后恢复原有 GUI 设置。

## 结果

2026-11-30，Windows，NVIDIA GeForce RTX 4070 Laptop GPU（8 GiB）。KBase/KRender/KEngine/KApp 与独立夹具的 x64 Debug/Release 构建均通过。固定布局的 18 个生产 shader + 4 个设备格式夹具变体通过编译、spirv-val 和 ABI 检查；Debug/Release 均完成固定路径的 65,536 条 GPU 记录与全部功能回归，验证层及同步验证无错误。所有保存图像与清理配置前归档的压缩输出逐像素一致（最大绝对差 0）。

| GPU 数值项目（每配置 65,536 条） | 默认 packed 结果 |
|---|---:|
| Direction 最大角误差 | 0.003618° |
| Direction p99 角误差 | 0.002932° |
| 正常 FP16 范围内 Li 最大相对误差 | 0.04871% |
| 重心坐标最大绝对误差 | 0.0000076592 |
| 256 档 roughness 的镜面/虚像分类不一致 | 0 |
| 所有 ID/state、FP32 位置/距离/PDF/cone、pixelIndex 不一致 | 0 |
| 合成 confidence 边界的比较变化 | 2 / 65,536 |

24 B Intersection 通过当前 cube 几何重建与图像对比。所有保存图像均有限；当前夹具的 HDR 饱和计数为 0，coverage 分类不一致为 0；最坏 RGB L1 相对差为 0.05326%，相机平移序列为 0.04224%。这些是该固定夹具的测量值，不代表任意场景误差上界。

### Release RTR 性能与资源需求

以下 baseline/packed 数据为本次 A/B 测量归档；生产代码与当前测试不保留旧布局切换。RayRatio=1、全尺寸 Resolve、ReuseCount=9、À-Trous=1、CollectDiagnostics 开启。对同一份合成输入和实际 RT cube 运行 baseline/packed；性能采集关闭验证层。12 帧预热 + 31 帧采样；每档分辨率仅分配一个反射实例。

| 尺寸 | 逻辑容量节省 MiB | VkMemoryRequirements 节省 MiB | 总反射中位数 ms（旧→新） | p95 ms（旧→新） | 中位数变化 |
|---|---:|---:|---:|---:|---:|
| 1920×1080 | 87.01 | 87.54 | 6.497 → 4.998 | 7.468 → 5.079 | -23.07% |
| 2560×1440 | 154.69 | 155.63 | 11.600 → 8.947 | 11.915 → 9.780 | -22.87% |
| 3840×2160 | 348.05 | 348.28 | 31.305 → 25.941 | 32.848 → 27.018 | -17.13% |

4K 反射资源逻辑容量：1930.078 → 1582.031 MiB（两条验证路径另各有 68 B 的 list header/args/diagnostics）；实际资源需求：1936.641 → 1588.359 MiB。

| 4K Pass | 中位数 ms（旧→新） | p95 ms（旧→新） |
|---|---:|---:|
| RayGen | 5.682 → 2.603 | 5.904 → 2.707 |
| Compact args | 2.059 → 2.078 | 2.087 → 2.118 |
| RT Trace | 2.525 → 1.799 | 2.592 → 1.832 |
| RT Shade | 4.026 → 2.882 | 4.061 → 2.950 |
| Reuse | 3.570 → 2.828 | 3.630 → 2.841 |
| Temporal | 1.766 → 1.606 | 1.776 → 1.613 |
| Blit | 1.049 → 1.046 | 1.069 → 1.074 |
| À-Trous | 2.211 → 2.211 | 2.212 → 2.212 |

RTR 档位不运行 SSR；SSR/Hybrid 已在功能和运动夹具覆盖，未对其另做高分辨率性能承诺。总耗时还包含未单独标记的最终 Diagnostics 扫描及全局 barrier，不应将各 Pass 独立中位数相加替代总量。

| allocator device-local 峰值 MiB（含夹具其余引擎资源） | 旧 live → 新 live | 旧 reserved → 新 reserved |
|---|---:|---:|
| 1080p | 1820.586 → 1733.047 | 1820.701 → 1733.162 |
| 1440p | 2301.086 → 2145.461 | 2328.506 → 2172.881 |
| 4K | 3599.082 → 3250.801 | 3718.024 → 3337.868 |

live 是已占用 suballocation，reserved 是已提交的 allocator pages；不含驱动/其他进程的内存，也不等于所有设备的显存峰值。精确字节、全部分辨率逐 Pass 中位数/p95、原始样本和其余 allocator 指标见 `Profile/verification.json` 与 `Profile/passes.csv`。

## 设备兼容与精度边界

- Ray/Sample/Intersection 只有 32/32/24 B 一条存储路径。HitInfo 只有设备不支持 R32_UINT 时自动使用 RGBA16F，不提供手动选择接口。
- 验证用例中的 confidence 接近 1e-4，FP16 量化可改变比较结果，统计中单独报告。当前 SSR 接受阈值为 0.15，初始化为 0、RT 为 1，不依赖该合成边界的精确值。
- UNORM16 重心坐标有场景尺度相关误差。巨大/细长三角形、极高 UV 密度及复杂动态材质需要目标场景验收；若精度或强 HDR 饱和不可接受，需要修改统一编码实现，不能靠曝光或降噪掩盖。
- 第一阶段测量设备的 maxComputeWorkGroupCount.x 为 2147483647，足以执行 4K RTR。后续生命周期优化已将 Trace/Shade 改为受设备上限约束的批次；256K 容量每批最多 4096 groups，见 [生命周期验证](ReflectionResourceLifetimeValidation.md)。
- 未将 capacity 降幅等同于带宽/耗时降幅；未采集 DRAM/L2/寄存器/occupancy 硬件计数。夹具结果不代替所有项目场景和设备的完整画质验收。
