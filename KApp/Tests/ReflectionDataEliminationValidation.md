# Reflection reconstruction and data elimination

验证结果为离线夹具运行的归档；夹具源码、工程文件与测试 Shader 已从生产提交移除。归档源码与日志保存在本地 `.codex-diagnostics/`，以下测试说明描述当时的验证过程。

基于 `92ba8c95` 及其上的全镜面调试改动实施。第一、二阶段的采样、Pass 顺序、BRDF、256K 分批、两张 Blur 复用、单套 History 和 fence 退役机制保留。本次没有生产优化开关、布局选择器、额外全屏重建缓存或 Pass Fusion。

## 最终生产布局

独立 Sample16、Ray12 以及 12/16 组合的 GPU 正确性检查通过，最终固定为 **Ray 12 B、Sample 16 B、Intersection 24 B、ResolvedHitT R32_FLOAT**。16/20 和中间 24 B Ray 只保留在离线归档中。

| 数据 | stride / 格式 | offset 与语义 |
|---|---|---|
| Ray | 12 B | Oct Direction 0、FP32 PDF 4、Oct Ng 8 |
| Sample | 16 B | half Li.rg 0、half Li.b + State/Backend 4、payload0 8、payload1 12 |
| Intersection | 24 B | 全部 ID/flags、UNORM16×2 barycentrics、FP32 HitT，沿用第二阶段 |
| ResolvedHitT | R32_FLOAT / 4 B | 有限正表面距离；其他为 0 |

Ray 的源像素/Jitter 由原始 rayIndex 和统一帧参数回放，不重跑 VNDF 或 Ng 四邻域。Valid 由 Oct direction 的 `0x80008000u` sentinel 恢复；编码器把 flags=Invalid 的写入规范为 sentinel，PDF 原样保留，未用 PDF 阈值替代 Valid。Ng 仍使用全部 32 bit Oct 编码。

SSR payload 仅为两个 FP32 HitUV；Reuse 用恢复位置与源 Origin 计算 HitT，原 SSR trace 的命中拒绝条件仍执行。RTR payload 为 FP32 HitT + Oct HitNormal；环境和其他状态 payload 全零。不存在 PixelIndex、Origin、ConeSpread、confidence、完整命中位置的逐元素存储。

## 公共重建和数据语义

`reflection_reconstruct.h` 集中原有源像素/Jitter、HiZ mip0 精确位置、GBuffer 深度回退、四邻域 Ng、primary origin bias 和 cone spread。方向采样、fallback、PDF 和四邻域 Ng 只在 RayGen 计算。消费者使用解码后的 Oct Ng 重建 Origin；RTTrace 和 Reuse 共用同一个方向归一化函数。primary bias 与二次光线的 `ComputeAdaptiveOriginOffset` 保持各自原来的公式。

每次 Execute 只构造一份 48 B 帧参数：`sizeFrameFlags`、`roughnessParams`、`rayRange`，成员 offset 为 0/16/32。尺寸、帧号、VNDF/Jitter/全镜面标志、roughness clamp 和 tMin/tMax 随同一帧 Camera/GBuffer/HiZ 提供给消费者。GBuffer 像素容量在 uint64 中检查，不超过 31-bit 索引范围。

SampleBuffer 仍由 SSR/RTR 统一写入、Reuse 统一读取。前两个 uint 保存 FP16 Li.rg 和 FP16 Li.b + 16-bit State/Backend；非有限 Li、负值和有限溢出继续按原规则清理或饱和至 65504。未重新采样 SceneColor，也未重新求光照。

- SSR 表面：payload 保存原始 FP32 HitUV，从该 UV 与 HiZ 恢复位置；边缘 confidence 按原公式直接重算。只在邻居背面检查需要时读取命中像素 GBuffer0 法线。
- RTR 表面：payload 保存 FP32 HitT 和 Oct HitNormal；Reuse 用 `Origin + TraceDirection * HitT` 恢复位置，confidence 为 1。RTShade 正常着色仍使用三角形/重心坐标位置，只在 PositionError 调试分支重建源 Origin。
- RTR 环境：payload 全零，confidence 为 1；HitT debug 使用统一 tMax。
- Invalid/Skipped/Unresolved：payload 全零，confidence 为 0。Compact 只读取打包后的 state。
- Reuse 先做 State/Valid/PDF/similarity 拒绝，再恢复候选几何。中间值保持局部，不创建重建图像缓存。

ResolvedHitInfo 的公共 getter 保持原签名，内容改为标量表面 HitT：有限正距离以外写 0，debug bypass 写 0。Temporal 保留 `HitT > 1e-3`，À-Trous 使用正 HitT。两者从当前 resolve 像素读取有效 GBuffer roughness，并覆盖全镜面模式；`<0.40` 与 `<=0.04` 阈值保持原值，不模拟旧 half/UNORM 量化。

`r32fStorageImageSupport` 默认 false，设备就绪后查询 optimal tiling 的 storage/sampled/transfer src/dst 支持。优先 R32_FLOAT；不支持则自动使用 R32_UINT（float 位模式），再回退 RGBA16F（有限 half 距离）。资源格式与 Reuse/Temporal/À-Trous shader 类型配对。格式兼容不构成布局选择器。

## 帧参数 ABI

| UBO | 字节数 | frame offset | rayRange 绝对 offset | batchInfo offset |
|---|---:|---:|---:|---:|
| RayGenParams | 48 | 0 | 32 | — |
| SSRParams | 80 | 32 | 64 | — |
| CompactParams | 32 | — | — | 16 |
| RTTraceParams | 80 | 16 | 48 | 64 |
| RTShadeParams | 128 | 64 | 96 | 112 |
| ReuseParams | 96 | 48 | 80 | — |
| TemporalParams | 96 | — | — | — |
| BlitParams / AtrousParams | 16 | — | — | — |

新增绑定顺延原空闲位置：RTTrace Camera/GBuffer0/HiZ 为 5/6/7；RTShade GBuffer3/GBuffer0/HiZ/Camera 为 21/22/23/24；Reuse HiZ 为 9；À-Trous GBuffer3 为 7。diagnostics-only、WRITE_VARIANCE 和设备格式兼容变体保留。

## 验证方法和归档

结果保存在 `.codex-diagnostics/reflection-elimination/`。`baseline` 包含修改前二进制、shader、工作树补丁及固定/运动/性能读回，不参与生产编译。`extraction` 保存公共逻辑抽取前后比较；`ray24` 保存中间布局源码和 SPIR-V ABI；`formal` 保存正式 16/20 候选；独立实验另存，不在生产保留双路径。


功能测试覆盖真实生产 shader、65536 条 SSBO 数值记录、全部十档 batch 边界、SSR/RTR/Hybrid/Disabled、debug 0～6、全镜面、VNDF/Jitter、Reuse 1/9、À-Trous 0～5、半/全分辨率 resolve、奇数尺寸、Resize/Reload/history reset、RT 不可用与初始化失败，以及 immediate/deferred pending-fence 退役。真实渲染器按 1/2/3 frames-in-flight 连续提交 36 帧，不用逐帧等待夹具代替。

51 个 shader 变体检查实际 ArrayStride/Offset、R32f/R32ui/RGBA16f 图像类型与嵌套帧参数布局。32 B Diagnostics、16 B PackingDiagnostics 和 24 B Intersection ABI 保持不变。

36 组同一次 GPU 输入上的重建检查覆盖近距离/深度断层、远距离及百万单位相机坐标、SSR 屏幕边缘、强 HDR、奇数尺寸、两种 RayRatio、VNDF/Jitter/全镜面。比较原始 Ng bias 与缓存 Ng 重建的 Origin，独立比较 SSR 的原始矩阵位置与 payload 恢复位置，并检查源像素复现和非有限值。roughness=0.2 的双平面用例实际执行 SSR 9-tap Reuse。测试专用 `reflection_ssr_reference.comp` 通过包含生产 SSR 代码保留原始 FP32 HitT，与同一批 Ray/Camera/GBuffer/HiZ 的恢复距离比较；20 B 参考记录只存在于测试，未增加生产缓存。首帧按原设计仅清 Compose，测试在有效工作帧检查资源。

性能关闭验证层及 Diagnostics，采用 12 帧预热 + 31 帧采样；诊断只在计时外执行一次。覆盖 cube、RT 密集 room、全 Miss，以及 Reuse 1/9 和 1080p/1440p/4K。记录各 Pass、整体中位数/P95、CPU 录制时间、逻辑容量、VkMemoryRequirements、allocator live/reserved 和退役峰值。最终候选采样期间不运行构建或其他 GPU 测试。基线其中一组存在早期构建时间窗重叠，见下方限制。

## 正式候选及最终验证

2026-12-01，Windows / VS2019 v142 / RTX 4070 Laptop 8 GiB。Debug/Release 构建、真实 GPU 功能及 Vulkan/同步验证已通过；最终 KApp 与独立夹具的 Debug/Release 构建均通过；Debug/Release × 1/2/3 帧在途六组均完成。日志仅豁免原有两个缺失 fallback 资产和恰好两条故意触发的 RT descriptor-limit 初始化失败。

| 项目 | 实测结果 |
|---|---:|
| 公共逻辑抽取的单帧/运动输出 | 17/17 逐位一致 |
| Oct 最大 / P99 角误差 | 0.003618° / 0.002932° |
| Li 正常 half 范围最大相对误差 | 0.04871% |
| SSR confidence GPU/CPU 公式最大误差 | 1.1921e-7 |
| 重心坐标最大绝对误差 | 7.6592e-6 |
| 同帧 Origin 最大误差（当前夹具） | 1.29709e-6 |
| 同帧 SSR 位置最大误差 | 0 |
| 同帧 SSR 原始/恢复距离（每配置 44871 命中） | 全部相等，最大误差 0 |
| 同一 RTR 命中的三角形/射线位置差（PositionError half 读回） | 3.36766e-5 |
| 源像素复现不一致 / 非有限 Origin | 0 / 0 |
| batch IDs/flags/HitT/Li/state 差异 | 0 |
| batch 重心编码差 | 0～1 级 UNORM16，六组均在原容差内 |

256 档 GBuffer roughness 中，`102/255 = 0.4` 的 `<0.40` 分类与旧 half 路径不同，符合采用直接 GBuffer 值的精度策略；不再保存旧 bit31。几何/置信度重建阶段不把全图逐位一致作为唯一验收。

Ray24 中间阶段只完成生产 shader 编译和 SPIR-V 24 B stride 检查，没有单独跑 GPU 图像验收；正式 Ray16/Sample20 路径完成初始 GPU 测试，最终 Ray12/Sample16 完成全部六组最终验证。

## 独立实验结论

| 阶段 | 布局 | 结果与归档 |
|---|---|---|
| 正式候选 | 16/20 | GPU ABI、功能、状态、重建和同步检查通过；`formal` |
| Sample16 | 16/16 | 原 SSR 拒绝条件保留，删除存储 HitT；独立 GPU 检查通过；`sample16` |
| Ray12 | 12/20 | sentinel Valid、PDF 和像素/Jitter 回放检查通过；`ray12` |
| 组合 / 最终 | 12/16 | 51 shader 变体与六组最终 GPU 验证通过；`combined` 性能、`final` 最终验证 |

按用户后续要求，超过 GPU 中位数 5% / P95 10% 的数据只记录，不阻塞本次布局选择，也未为满足阈值追加性能复测。生产保留显存最少且通过当前 GPU 正确性检查的 12/16 布局。

## 性能、容量和限制

性能原始数据为 `baseline/Profile-*` 与 `combined/Profile-*`；六个 scene/reuse 组合共 60 档，均为 12 帧预热 + 31 帧采样。各 Pass、CPU 录制和 allocator 峰值保存在 `passes.csv` 与 `verification.json`，完整对比为 `combined/performance-comparison.json`。

60 档中有 **11 档**超过上述任一阈值。原始记录的最大中位数回退为 **42.05%**，最大 P95 回退为 **73.22%**，本次未宣称性能全部达标。

| 场景 / Reuse | 宽度 | 中位数 ms（第二阶段→本次） | P95 ms（第二阶段→本次） | 中位数变化 |
|---|---:|---:|---:|---:|
| SSR 高命中 / 9 | 1920 | 2.427 → 1.719 | 2.896 → 2.482 | -29.15% |
| SSR 高命中 / 9 | 2560 | 4.451 → 4.121 | 4.827 → 4.956 | -7.41% |
| SSR 高命中 / 9 | 3840 | 10.502 → 7.580 | 11.036 → 8.350 | -27.83% |
| RT 密集 / 9 | 1920 | 3.935 → 3.897 | 4.114 → 4.667 | -0.99% |
| RT 密集 / 9 | 2560 | 10.738 → 7.581 | 16.441 → 8.297 | -29.40% |
| RT 密集 / 9 | 3840 | 15.886 → 15.662 | 16.407 → 16.255 | -1.41% |
| 全 Miss / 9 | 1920 | 6.010 → 5.408 | 7.199 → 6.479 | -10.02% |
| 全 Miss / 9 | 2560 | 7.605 → 6.023 | 12.583 → 6.490 | -20.80% |
| 全 Miss / 9 | 3840 | 14.657 → 13.693 | 15.702 → 14.410 | -6.58% |

SSR 高命中性能输入为 roughness=0.03，受原 mirror guard 限制实际为 1 tap；实际 9-tap SSR 已在 roughness=0.2 的同帧正确性用例覆盖，未另采该组合的性能。

超阈值最大中位数出现在 cube / Reuse=1 / 1080p RTR（3.542 → 5.032 ms）；最大 P95 出现在 miss / Reuse=1 / 4K RTR（14.659 → 25.392 ms）。基线 `Profile-miss-1` 的运行窗口 22:10:43～22:12:22 与 KBase Debug 构建 22:11:26～22:11:55 相交，该组仅作为观察记录。原始数据全部保留，没有据此认定某个具体原因。

4K 全分辨率、无滤波、R32F 下，反射逻辑容量为 **733.7349 MiB**（含 564 B header/args/diagnostics），相对第二阶段再省 **284.7656 MiB**；开启 Variance 后为 **797.0162 MiB**。正式 16/20 候选对应的无滤波容量为 797.0162 MiB。

| RT 密集 / Reuse=9 / 有滤波 | 逻辑 MiB | VkMemoryRequirements MiB | allocator live / reserved 峰值 MiB（全引擎） |
|---|---:|---:|---:|
| 1920 | 203.754 | 212.719 | 1544.652 / 1546.676 |
| 2560 | 357.563 | 373.500 | 1799.156 / 1815.934 |
| 3840 | 797.016 | 801.001 | 2472.137 / 2480.243 |

4K 无滤波实际需求为 **737.2505 MiB**；同一 room/Reuse=9 运行的 allocator live/reserved 峰值为 **2408.262 / 2408.399 MiB**，device-local 为 **2399.543 / 2399.658 MiB**，均含夹具其余引擎资源，不能当作反射独占容量。

最终 65×37 的 36 帧真实渲染序列中，观测到的退役逻辑峰值为 0（统计时 fence 已完成）；独立的未提交/未完成 fence 用例确认 67360 B RT 资源在 immediate/deferred 路径保留至完成。尚未单独测量 1080p/1440p/4K 连续切换下的退役峰值。

## 验收范围

旧第二阶段高分辨率 A/B 输入复现差异继续保留在生命周期报告，本次没有把定位旧差异作为开工条件。新增同帧检查直接共享一次 GPU 的 Camera/GBuffer/HiZ/Ray/Sample；离线多次运行比较仍单独报告输入和输出差异。Sample16 的跨运行比较也观察到 Ray Direction/PDF/Ng 不同（已单独核查的三个捕获中 PixelIndex 与状态一致），未把这些图像当作同一 GPU 输入；记录在 `sample16/formal-comparison.json`。最终六组各有 17 份单帧/运动图像，差异统计位于 `offline_image_comparison`，不标记为逐位验收通过。

固定合成输入与 cube/room TLAS 不能代替全部产品场景。复杂薄几何、生产材质 normal map/镜像变换、接触漏光、自相交及长时间运动拖影的人工验收范围，必须与数值和性能结果区分，不能由“无验证层错误”推导出任意场景画质已通过。

验证于 2026-12-01 执行，2026-12-02 整理交付。生产改动保留原有全镜面调试功能；反射测试夹具不纳入提交。
