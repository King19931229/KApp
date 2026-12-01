# Reflection resource lifetime and capacity

验证结果为离线夹具运行的归档；夹具源码、工程文件与测试 Shader 已从生产提交移除。归档源码与日志保存在本地 `.codex-diagnostics/`，以下测试说明描述当时的验证过程。

当前第三阶段的生产 ABI、重建规则与验证见 [ReflectionDataEliminationValidation.md](ReflectionDataEliminationValidation.md)。本文保留第二阶段归档；下述旧 stride、图像编码和性能数据不代表当前生产布局。

基于 `cbaa2e019840fc6b7b3cd61d88014de170e52245` 上已经完成的压缩工作区实施。Ray / Sample / Intersection 的 stride 仍为 32 / 32 / 24 B，HitInfo 保持 R32_UINT，并根据设备能力自动兼容 RGBA16F。四参数 Init 和原有渲染设置保持不变；生产没有容量选择器、优化启停、双缓冲 History 或未分批回退。

## 所有权和同步

- Compose 的对象和 FrameBuffer 身份保持稳定；Disabled 和 RTR 不可用输出零 RGBA。清空只绑定 Compose，不依赖滤波资源。
- 工作资源在首次执行需要它们的模式时创建。SSR 不拥有 RTList / Intersection / IndirectArgs；关闭滤波不拥有 Variance。32 B Diagnostics 和 16 B PackingDiagnostics 在反射工作期间保留，使用设备本地内存；诊断关闭时读取接口返回零，开启时使用现有 Buffer Read/readback 接口，调用应在安全的帧完成边界进行。
- SSR diagnostics-only 变体不声明 RTList 和 Args。`rtDispatched` 只统计实际 RT 候选派发数，SSR 为零；`unresolvedAfterAll` 统计 SSR 后仍未解决的候选，结构仍为 32 B。
- Blur0 / Blur1 分别复用 ResolvedColor / TempFinalMoments，只有一个 owner。Temporal 完成后才覆写前者，Blit 更新 History 后才覆写后者；每个 À-Trous dispatch 的输入和输出不同。
- HistoryColor / Moments / NormalDepth 各一张。Temporal 只读，随后 Blit 写入新历史；保留 TempColor / TempMoments。Reflection 仍位于 graphics queue 0，沿用现有 compute barrier 和提交顺序。
- 变更的 Pipeline 与资源一起按最后使用的主帧完成 fence 退役；不原地 UnInit/重绑已退役 Pipeline。稳定帧不重建。需要初始化资源或改变绑定集合时，先排空已派发的 RHI CPU 录制任务，避免并发访问共享上传命令池；该等待不等待 GPU 完成。GPUScene/TLAS 暂时不可用时立即 fallback，RT 工作资源最多保留连续三个主帧（RTR 包含公共 Ray/Sample/history，避免可用性抖动时反复重建）；实际释放还须等最后使用的 fence。RT Pipeline 初始化失败后，相同模式和 texture descriptor 数量保持 fallback；切换模式/启停、Resize、Reload 或 descriptor 数量变化时重试，避免每帧重复分配/编译。
- 尺寸改变及 UnInit 使用渲染器已有 GPU 安全边界，Compose 原地调整尺寸。相同尺寸 Resize 只重置历史。Reload 使用现有显式等待边界重新加载 shader，随后重建 Pipeline；常规帧及模式切换没有新增全设备等待。
- 延迟分配后，现有 Buffer/中间图像 getter 在资源不需要时可能返回空指针。Compose 始终有效。

## 分批 ABI

固定内部容量为 262144 条，并受 rayCount、设备单轴 workgroup 数和 storage range 限制。CPU 计算使用 uint64。RTList 保持全量；Compact 一次生成全部批次的 16 B `uvec4` 参数，包括 X=0 的空批。每批 Trace→Shade，Intersection 使用批内索引，Ray/Sample 使用原始 rayIndex。全部批完成后再统计和 Reuse。

| UBO | 字节数 | rayRange offset | batchInfo offset |
|---|---:|---:|---:|
| RayGenParams | 48 | 32 | — |
| SSRParams | 48 | 32 | — |
| CompactParams | 32 | — | 16 |
| RTTraceParams | 48 | 16 | 32 |
| RTShadeParams | 96 | 64 | 80 |
| ReuseParams | 64 | 48 | — |

Trace/Shade 的 batchInfo 为 `(listBase, capacity, 0, 0)`；Compact 为 `(capacity, maxBatches, 0, 0)`。C++ static_assert 与实际 SPIR-V 检查对应布局。ExecuteIndirect 增加默认零的 uint64 字节 offset，贯穿录制、deferred payload、immediate 和 Vulkan；后端拒绝非间接 Buffer、非四字节对齐及不完整/越界的 12 B command。

沿用后端已有的 compute→DRAW_INDIRECT 参数 barrier、Trace 写→Shade 读和后续 compute 依赖。计时包含每批自动 barrier 和空批录制开销；不声称空批免费。4K 256K 容量最坏 32 批，每批最多 4096 groups。

## 验证方法

扩展既有独立 Reflection 夹具和 Python runner，不增加生产测试钩子。输出位于 `.codex-diagnostics/reflection-lifetime/`，基线为 `baseline/Reference`，最终结果为 `fixed`。

- 30 个 shader 变体通过真实编译、spirv-val、Offset/ArrayStride、整数图像类型检查，包含无 Variance、SSR 诊断和两种 HitInfo 格式。
- 原有 65536 条 packing 数值记录继续验证 sentinel、FP16 边界、重心坐标和粗糙度分类。
- NormalDepth 单套先独立验证，再合并 Color/Moments。前三项保存的 17 份单帧/运动输出与扩展夹具生成的修改前基线逐位一致。
- SSR/RTR/Hybrid/Disabled、diagnostics、debug、À-Trous 0～5、半/全 resolve、奇数尺寸、Resize、Reload、RT 不可用、真实 RTShade 初始化失败和 RGBA16F 资源/shader 兼容路径均有用例。初始化失败通过测试进程临时降低 sampler limit 触发，恰好两条预期错误单独识别，其余验证错误仍使测试失败。
- pending-fence 用例同时覆盖 immediate/deferred RHI，旧资源在未提交的真实完成 fence 下保持存活；提交并完成后释放。受控用例待退役逻辑载荷为 67360 B。
- 分批覆盖 0、1、63、64、65、B−1、B、B+1、2B 和最大容量，并验证空批参数完全覆盖、每条原始光线的状态、完整命中记录及非法 offset 拒绝。单 dispatch 参考容量只由测试子类准备，生产不含参考路径。
- 分批夹具使用精确二进制坐标，并检查两次输入 Ray 逐位相同。ID/flags/hitT、辐射、confidence、normal、state 要求逐位一致；重心舍入最多一档 UNORM16，当前盒体位置误差上限 4e−5，实际最大值写入 batch.json。
- 真正的渲染器循环按 1/2/3 frames-in-flight 初始化，连续提交 36 帧，涵盖稳定历史、相机/物体运动和模式切换；仅在序列末尾等待。lifetime.json 记录退役逻辑峰值及 allocator live/reserved 峰值。

2026-11-30 的 x64 Debug/Release × 1/2/3 frames-in-flight 六组功能及 ABI 回归均通过。每组包含 65536 条 packing 记录、17 份图像、十档 batch 边界和 36 帧真实连续提交；batch.json 的实际重心编码差及 Sample 位置差均为 0。早期 Release 运动序列有少量 FP16 分量差异，因此不将这六组统称为逐位一致。2026-12-01 的最终 Release 验证层运行 `fixed/Validation-Final` 则有 17/17 份历史基线图像逐位一致。runner 现已将生命周期基线的逐位比较作为独立硬检查，不再以均值误差容差代替该项。

日志中两条故意触发的 RT 初始化错误，以及修改前已存在的 `Textures/Error.png` / `Materials/Missing.mtl` 缺失消息单独识别；其他错误不予忽略。最终运行无 Vulkan、同步或线程验证错误。

| 阶段 | 可独立审查的内容 | 已归档的验证 |
|---|---|---|
| 按需分配 | Compose clear、资源准备、局部 fence 退役、SSR diagnostics、Variance 变体 | `stage1/Debug`、`stage1/shaders` |
| 两张 Blur 复用 | ResolvedColor / TempFinalMoments 的使用时序和无独立 owner | `stage2/Debug` |
| 单套 History | 先 NormalDepth，再 Color/Moments；删除历史索引和重复 Pipeline | `stage3/Debug`、`baseline-comparison.json` |
| Intersection 分批 | Compact args、批内命中索引、Trace→Shade、RHI 间接 offset | `fixed/Debug-{1,2,3}`、`fixed/Release-{1,3}`、`fixed/Profile` |

前三阶段的头文件和实现快照保存在各 stage 目录；四阶段合并后的生产 diff 保持未提交。基线二进制、固定输入和运动序列保留在 `baseline`，不参与生产编译。

## 性能与限制

性能在固定场景中记录各 Pass GPU timestamp、整体中位数/P95、CPU 录制时间、逻辑容量、VkMemoryRequirements 和 allocator live/reserved。Trace/Shade 分批时间累计全部 dispatch，不只取最后一批。计时前连续运行约 1.5 秒以稳定 GPU 负载，再重置测试历史；每档预热 12 帧，统计随后 31 帧。静态输入的计数器在预热边界及末帧读取，采样期间不逐帧 staging readback；完成后只回收当前测试帧的 descriptor / dynamic uniform，不更改 GPUScene 的帧票据。

性能采集关闭验证层，A/B 串行执行，期间不运行构建或其他 GPU 测试。旧反射类由修改前源码离线重编译，使用相同夹具及独立的旧 shader 命名空间；当前程序不包含旧算法。`gpu-clock.csv` 记录实际时钟和功耗，不修改系统电源或 GPU 时钟设置。

4K 全分辨率、R32_UINT、256K batch 时，理论反射载荷从 1582.03125 MiB 降至滤波开启的 1081.78125 MiB，关闭时为 1018.5 MiB；另计少量 args/header/diagnostics。保留页和退役期间的旧资源单独统计，不能把 allocator reservation 当作资源 live bytes。

## 实测结果（2026-12-01）

Windows / RTX 4070 Laptop 8 GiB，Release，RayRatio=1、全尺寸 Resolve、ReuseCount=9、À-Trous=1、Diagnostics 开启。SSR 高命中输入使用两张相对的镜面，HiZ 由现有生产 reduction Pipeline 构造；三个分辨率的接受率约 65.45% / 65.48% / 65.43%。Hybrid 强制 SSR 全 Miss。以下为 `baseline/Steady` 与 `fixed/Steady` 的同协议观测值；固定输入复现的验收限制见下一节。

| 场景 | 分辨率 | GPU 中位数 ms（旧→新） | GPU P95 ms（旧→新） | 中位数变化 |
|---|---|---:|---:|---:|
| RTR | 1080p | 6.249 → 4.163 | 6.564 → 4.653 | −33.38% |
| RTR | 1440p | 11.129 → 6.816 | 12.917 → 7.174 | −38.76% |
| RTR | 4K | 27.402 → 15.665 | 31.361 → 16.464 | −42.83% |
| SSR 高命中 | 1080p | 4.810 → 2.621 | 5.145 → 3.080 | −45.52% |
| SSR 高命中 | 1440p | 7.265 → 4.700 | 8.279 → 5.058 | −35.30% |
| SSR 高命中 | 4K | 16.232 → 10.952 | 17.700 → 11.474 | −32.53% |
| Hybrid 全 Miss | 1080p | 6.236 → 3.839 | 6.573 → 4.304 | −38.44% |
| Hybrid 全 Miss | 1440p | 9.219 → 6.858 | 9.856 → 7.270 | −25.61% |
| Hybrid 全 Miss | 4K | 29.625 → 15.438 | 35.364 → 16.015 | −47.89% |

4K RTR 关闭滤波为 22.412 → 13.923 ms，中位数下降 37.88%。这些样本没有触发 GPU 中位数回退 5% 的容量调整条件，内部常量保持 256K，未增加容量选择器。逐 Pass 中位数/P95 保存在两份 `steady-verification.json`；原始 31 帧样本在 `passes.csv`。

分批增加 CPU 录制开销。RTR 的 CPU 中位数在 1080p / 1440p / 4K 分别为 0.443→0.794 / 0.467→1.175 / 0.483→2.297 ms；该计时含夹具的逐批 timestamp 录制，不含完成 fence 等待。SSR 对应为 0.361→0.285 / 0.349→0.292 / 0.381→0.324 ms。

| RTR | 逻辑 MiB（旧→新） | VkMemoryRequirements MiB（旧→新） | 逻辑节省 MiB |
|---|---:|---:|---:|
| 1080p | 395.508 → 274.945 | 409.746 → 283.910 | 120.562 |
| 1440p | 703.125 → 484.125 | 728.438 → 500.063 | 219.000 |
| 4K | 1582.031 → 1081.782 | 1588.359 → 1085.766 | 500.250 |

4K 无滤波的逻辑容量为 1018.501 MiB，资源需求为 1022.016 MiB，相对第一阶段分别节省 **563.531 / 566.343 MiB**。上表包含 header、args 和两份 diagnostics 的实际字节数。

| RTR，含夹具其余引擎资源 | allocator live MiB（旧→新） | allocator reserved MiB（旧→新） |
|---|---:|---:|
| 1080p | 1741.555 → 1615.781 | 1746.378 → 1626.524 |
| 1440p | 2153.969 → 1925.656 | 2187.543 → 1958.561 |
| 4K | 3259.309 → 2756.840 | 3328.738 → 2803.066 |

device-local live 峰值依次为 1732.898→1607.063 / 2145.312→1916.938 / 3250.652→2748.059 MiB；对应 reserved 为 1737.699→1617.783 / 2178.864→1949.820 / 3320.058→2794.262 MiB。不是驱动或整机总显存。

36 帧真实小尺寸序列中，帧回调观察到的待退役逻辑峰值为 0（观察时 fence 已完成）；受控 pending-fence 测试明确保留 67360 B，直到提交完成后释放。高分辨率、带负载的连续模式切换退役峰值尚未采样，不能由稳态容量推算成实测值。

## 未通过项与边界

**固定输入 A/B 复现仍是验收 blocker，当前不标记完整画质验收通过。** 对所有高分辨率保存记录逐条比较后，部分用例的 Ray 在 Trace 之前已不逐位一致；CPU Camera 数据相同，Ray origin 的最大差约 1.5e−6，PDF 最大差约 0.0151。同一当前程序的两次 4K RTR 运行也出现该差异，源头尚未定位。报告保存在 `fixed/Steady/ab-record-comparison.json`。因此表中的性能是观测结果，不能替代完全固定输入的最终 A/B 验收。

在输入确实逐位一致的隔离分批夹具中，十档边界的完整命中与 Sample 差异均为 0；1080p RTR、1080p Hybrid 全 Miss、1440p SSR 高命中等离线用例的 Ray / Sample / HitInfo / 最终图像也全部逐位一致。但其他高分辨率最终图像仍有差异，不能仅凭均值小而忽略。保留原始读回、当前生产实现和该 blocker，不增加隐藏回退。

当前设备的验证不能代替真实无 Ray Query 硬件、其他 GPU 或所有复杂材质/高 UV 密度场景；硬件不支持场景使用能力屏蔽及 RGBA16F 夹具检查资源/绑定路径。未单独验收关闭 Diagnostics 时的性能，也未完成上述高分辨率退役峰值采样。GPU-assisted validation 和 RenderDoc 捕获不作为已完成项目。
