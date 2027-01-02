# KMatC 与材质运行时

在仓库根目录用 VS2019 x64 开发者命令行运行。项目引用会构建 KBase，编译器、验证器和反射库使用仓库内的 x64 Release 静态库。检查过程不创建窗口或 GPU 设备。

```powershell
msbuild Tools/KMatC/KMatC.vcxproj /p:Configuration=Release /p:Platform=x64 /m
$c = ".\Tools\KMatC\bin\x64\Release\kmatc.exe"
& $c schema --json
& $c check Product/Materials/HologramDissolve.kmat --json --spirv
& $c check Product/Materials --json --variants
& $c emit Product/Materials/Missing.kmat --pass shadow
& $c emit Product/Materials/Examples/WindLeaves.kmat --pass vertex
& $c fmt Product/Materials/Examples/WarmGrade.kmat
```

默认资源根目录为当前目录下的 `Product`，Shader 根目录为资源根目录下的 `Shaders`。可用 `--resource-root` 和 `--shader-root` 单独指定。父材质和纹理路径相对资源根目录，Shader 文件和 imports 相对 Shader 根目录。

## 检查和报错

- `check` 校验语法、声明和实例覆写、单层继承、参数类型与范围、纹理和 Shader 引用。单文件的 JSON 是一个对象，目录检查递归处理所有 `.kmat`，返回按路径排序的对象数组。全部通过返回 0，存在错误返回 1。
- `--spirv` 根据材质生成 BasePass、预深度、阴影或透明 Pass。custom 同时编译并链接 VS 和 FS。每个模块经过 SPIRV-Tools 验证，普通材质 UBO 使用 SPIRV-Cross 逐项核对字段名、偏移、大小、尾部标志和对齐后的总大小。同一批次只复用成功的相同模板编译结果，仍逐个检查实例。
- `--variants` 包含 `--spirv`，对适用的材质追加 GPUScene、动态阴影、虚拟几何、普通和 GPUScene 虚拟纹理、虚拟纹理反馈、深度剥离和 ABuffer 检查。虚拟纹理检查覆盖仅首槽启用和所有声明槽位同时启用两种情况。带 vertex 的模板还验证局部光、级联阴影和 GPUScene 顶点着色器。
- `emit` 输出带来源注释的展开代码。可选 `--pass basepass|prepass|shadow|translucent|custom|screen|vertex`。custom 按顶点、片元顺序输出两份源码。
- `fmt` 将格式化结果写入标准输出，保留注释、字符串及内嵌 GLSL 代码块。需要落盘时先写入另一个文件，避免重定向截断输入。
- 行列从 1 开始。内嵌 GLSL 的 source ID 为 1，外部 GLSL 和宿主通过 source ID 0 回查行号。glslang 通常只提供行号，列号取该行首个匹配的报错符号，无法定位时为 1。使用 `emit` 可以查阅生成代码。
- 基础检查适合编辑时调用。首次调用 glslang 有初始化成本，检查多个实例时优先传目录。

## 资产与接口

[HologramDissolve](../../Product/Materials/HologramDissolve.kmat) 展示导入函数库和内嵌 surface，[FrostedGlass](../../Product/Materials/FrostedGlass.kmat) 展示透明材质。[Missing](../../Product/Materials/Missing.kmat) 是 [PBRMetalRough](../../Product/Materials/Templates/PBRMetalRough.kmat) 的实例。另一套工作流见 [PBRSpecGloss](../../Product/Materials/Templates/PBRSpecGloss.kmat)。

实例可覆写 `blend`、`two_sided`、参数值和纹理绑定。过滤方式支持 `linear`、`nearest`，寻址方式支持 `repeat`、`clamp_to_edge`、`mirrored_repeat`、`clamp_to_border`。向量构造器须写满分量。标准 PBR 的裁剪由 `blend = masked` 启用，阈值取 `alphaMaskCutoff`。自定义 surface 未声明阈值时使用 0.5。

[KMaterialLang](../../KBase/Publish/Material/KMaterialLang.h) 使用调用方传入的读取回调。调用 `Parse` 或 `ConvertFromMeshRawMaterial` 后可直接读取初始参数字节。导入时内嵌纹理借用原网格的 codec，上传完成前必须保留网格数据。`_kmatFlags` 的低 8 位为逐槽手动 sRGB 解码标志，第 8 位表示法线图已就绪，第 16 到 23 位表示逐槽纹理已就绪。运行时按真实格式更新解码位。

`EmitGLSL` 返回生成头文件、虚拟文件、直接引用的 Shader 依赖和内容哈希。将生成头以 `material_generate_code.h` 注册到 IKSourceFile，并注册 `includeSources` 和共享的 `binding_generate_code.h`。展开宿主后调用 `FinalizeGLSL` 恢复正确行号。模板哈希包含模板文本、直接导入和阶段文件内容、有效混合模式和双面状态。嵌套 include 与公共宿主的变更仍需由 Shader 依赖追踪处理。

## 法线贴图编码

名为 `normal` 的槽使用线性采样。推荐声明如下。

```glsl
normal : tex2d(srgb=false, default=flat_normal, normal_encoding=auto);
```

`sample_normal(uv)` 返回按 [0,1] 存储的切线空间 XYZ。内置 PBR 会转换到 [-1,1] 并应用切线基。其他槽按各自的声明采样，即便引用同一张纹理也不会被强制重排。光栅、GPUScene 和光追共用 [法线解码函数](../../Product/Shaders/material/material_types.h)。编码随绑定更新，使用 `_kmatFlags` 第 9～10 位，不增加 Shader 变体。

| normal_encoding | 输入约定 |
| --- | --- |
| auto（默认） | ASTC 的 KTX2 文件带 `KTXwriterScParams` 中的 `--normal_mode` 时使用 ra。BC5_UNORM 和 R8G8_UNORM 使用 rg，BC5_SNORM 使用 rg_snorm。其他情况使用 xyz。 |
| xyz | RGB 保存三个分量，保留滤波后的长度用于高光抗锯齿。 |
| ra | R、A 保存 X、Y，适用于 toktx 的 ASTC 法线压缩。 |
| rg | R、G 保存 [0,1] 编码的 X、Y。 |
| rg_snorm | R、G 已经是 [-1,1] 的有符号数。 |

两分量输入在材质采样后重建正 Z。导出工具若删除了 KTX2 元数据，请在母材质中明确指定编码，或重新导出并保留元数据。加载器不会根据文件名或画面灰度猜测编码。运行时仍要求纹理本身为线性格式。

## 运行时与热重载

引擎文件材质使用 `.kmat`。启动缺省材质为 `Materials/Missing.kmat`。旧 XML 加载器、保存器和编辑器入口已移除，磁盘上的旧 XML 文件仅作历史备份。Wavefront OBJ 的同名 `.mtl` 由模型导入器单独处理。模型导入时按工作流复用 PBR 模板，每个子网格持有单独的参数和贴图。

在 ImGui 检查器中展开单个实体的 Materials。范围参数显示滑条，其他参数按类型编辑。文件材质可按 Reload Material。按钮下方会显示上次重载结果。失败时可在渲染日志中查看报错。重载在渲染线程执行，会重读父模板和 GLSL 引用。文件未改变的同名同类型参数保留当前编辑值，文件新值优先。失败时保留上一次可用的材质。修改公共渲染宿主时需重载对应 Shader。网格域和屏幕域之间需要重新连接渲染图。

`IKMaterial::SaveAsFile` 在原始声明上更新数值参数，重新校验后原子写入。实例会补写缺少的覆盖项。纹理路径、渲染状态与 GLSL 仍由源文件管理。导入材质没有源声明，不能直接保存为文件。

| 绑定 | 用途 |
| --- | --- |
| 0 到 7 | 每材质最多八张纹理。异步未完成时使用 white、black 或 flat_normal。普通纹理存在性和色彩空间由运行时标志控制。 |
| 8 到 11 | 虚拟纹理物理页。GPUScene 的 16 个绑定字中，前八项保存纹理索引，后八项保存虚拟纹理 ID。 |
| 12 到 15 | 深度剥离与 ABuffer。体素化在独立通道使用 12 到 14 号采样器。 |
| 16 到 23 | 静态和动态级联阴影。 |
| 24 到 29 | 漫反射环境、镜面环境、BRDF 查找表、阴影图集和两张 LTC 表。 |
| 30 到 31 | 屏幕域的上游颜色与 GBuffer 法线深度。 |

## 屏幕域

通过 `IKPostProcessManager::CreatePass()` 创建节点，用 `node->CastPass()->SetShader("postprocess/screenquad.vert", "Materials/Examples/WarmGrade.kmat")` 指定材质。把前一节点的输出 0 接到新节点的输入 0，连接完成后调用 `Construct()`。屏幕域可读取 `in.uv`、`in.color` 和以秒为单位的 `scene.time`。

| 域 | 示例和约定 |
| --- | --- |
| post_process | [WarmGrade](../../Product/Materials/Examples/WarmGrade.kmat) 用 `out.color` 替换颜色。 |
| decal | [FloorMark](../../Product/Materials/Examples/FloorMark.kmat) 由 GBuffer 重建 `in.world_pos`、`in.normal` 和 `in.depth`，按输出透明度叠加到颜色。不会回写 GBuffer。 |
| volume | [LowMist](../../Product/Materials/Examples/LowMist.kmat) 沿相机到可见表面的射线进行 32 步积分，输出 `out.albedo`、`out.extinction`、`out.emissive`。 |
| ui | [Reticle](../../Product/Materials/Examples/Reticle.kmat) 使用 `out.color.a` 混合全屏图层，在原生 UI 绘制前执行。 |

## 顶点位移与光照模型

[WindLeaves](../../Product/Materials/Examples/WindLeaves.kmat) 的 `vertex` 钩子读取局部 `in.position`、`in.normal`、`in.uv` 和 `scene.time`。局部位移 `out.offset` 每轴限制为 ±1，网格剔除边界同步扩展。基础通道和虚拟纹理反馈分别计算当前帧和上一帧位置，使用同一份当前参数。普通阴影、局部光与级联阴影使用当前帧位移。光追仍使用未变形的 BLAS 和标准 PBR 参数近似，自定义表面没有逐命中 GLSL 求值。虚拟几何导入走内置 PBR，未提供自定义顶点位移入口。

延迟渲染将 GBuffer 第 3 号目标扩为 RGBA8。前两个通道仍是金属度与粗糙度，后两个通道记录模型编号与强度。可声明 `model_strength : float = 0.75 [0..1];`，缺省强度为 1。foliage 使用背光透射，[clearcoat](../../Product/Materials/Examples/clearcoat.kmat) 叠加介质高光，[subsurface](../../Product/Materials/Examples/subsurface.kmat) 使用包裹漫反射，[anisotropy](../../Product/Materials/Examples/anisotropy.kmat) 使用投影世界轴近似切线。模型只影响延迟光照。分块计算和普通片元延迟光照共用 [deferred_material.h](../../Product/Shaders/shading/deferred_material.h)。自定义 VS/FS 由普通绘制路径执行。

## 回归测试

```powershell
python KApp/Tests/KMaterialLangTests.py -v
msbuild KApp/Tests/KMaterialCoreTests.vcxproj /p:Configuration=Release /p:Platform=x64
& .\KApp\Tests\bin\Release\KMaterialCoreTests.exe
```

核心测试也支持 Debug。它会从仓库根目录读取两套真实 PBR 模板。

## Shader 变体

旧的 `--variants` 保留原有采样集，适合快速检查额外宿主。以下命令从仓库根目录运行，复用引擎的材质 Pass、位编码和宏输出。

```powershell
$c = ".\Tools\KMatC\bin\x64\Release\kmatc.exe"
& $c permutations --schema --json
& $c check Product/Materials --variants=reachable --json
& $c check Product/Materials --variants=all --json
& $c check Product/Materials/Templates/PBRMetalRough.kmat --variants=all --pass basepass --json
```

- `reachable` 使用实际实例的 VT 掩码、三组代表性顶点输入和合法绘制模式。它不扫描场景模型。
- `all` 对每个 Surface 宿主枚举合法顶点输入与已声明纹理槽的 VT 子集。屏幕域使用全屏路径，Custom 使用实例掩码。每个阶段独立编译、验证 SPIR-V 和反射，再按配对检查接口。独立 Compute Pass 仍运行各模块的专项测试。
- `observed` 校验运行时采集的请求。启动应用前给 `KAPP_SHADER_MANIFEST` 指定可写 JSON 路径，父目录需存在。每次启动重写文件，记录包含预热在内的去重请求。程序退出后运行下列命令。扫描整个 Materials 目录时可还原导入器对内建 PBR 模板做的透明度和双面特化。

```powershell
& $c check Product/Materials --variants=observed --manifest requests.json --json
```

版本 1 的清单是数组，每项含 `version`、`templateHash`、`pass`、`vsKey`、`fsKey`。模板身份或编码不匹配会使检查失败，需重新采集。汇总 `coverage.checkedPairs` 时排除 `reusedTemplate=true` 的重复模板。未被所选 Pass 或清单命中的文件标为 `applicable=false`。命令返回非零时检查 diagnostics 和对应的失败组合。
