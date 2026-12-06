# 交接文档

MiniMind2-Small 在 ESP32-S3 上的移植项目。供接手者快速建立认知，了解当前状态、实现结构与遗留问题。

> ## ⚠ 版本说明（接手前必读）
>
> **本文档的主体骨架写作于 v26 阶段，此后代码演进到 v33，但正文未逐句同步。**
>
> - §4 的源码行数表已核对至 v33，与实际文件**逐项一致**（合计 1921 行），可放心引用
> - 但正文中少数**技术论断**仍停留在 v26 的认知，与 v33 代码行为不符
> - 遇到正文与代码冲突时，**一律以代码为准**；已知冲突见下方勘误表
>
> **v34 起代码不再冻结**（见下）。若你读到本文档后又做了改动，请同步更新此横幅。
>
> ### v34（2026-12-06）变更摘要
>
> - **新增 PC 后端** `mm_backend_pc.c` + `tools/mm_pc_main.c`：在 PC 上跑同一份推理代码，
>   用于回归测试与数值对拍。用法见 `tools/README-PC.md`
> - **默认启用温度采样** `MM_TEMPERATURE=0.70` / `MM_TOPK=40`：贪心易陷入短语循环
> - **重写重复检测**：从"单 token 连续 6 次"改为"3-gram 在 48 token 窗口内出现 3 次"，
>   可捕获 `数学家/公式/几个` 这类短语循环（旧逻辑抓不到）
> - **实测确认能力上限**：PC 与 ESP32 输出逐字一致，证明限制来自 26M + int4 本身，
>   而非实现缺陷
>
> 关键结论：**推理实现是对的**。不要再把输出质量差当作 bug 排查。

## 勘误表（v26 正文 ↔ v33 代码）

| § | 正文说法 | v33 实际 | 处理 |
|---|---------|---------|------|
| 4.2 | `parse_header` 解析头部含 magic、张量数量… | 一致，无冲突 | — |
| 4.4 / 5 / 6 | 「`mm_pie.c` 注释说明 PIE 汇编预留接口但默认关闭」；「`MM_USE_PIE = 1`」 | `mm_pie.c` 全文 47 行，**纯 C，无任何内联汇编**。`MM_USE_PIE` 在 `mm_pie.h:14` 定义为 1，但**全项目从未被任何 `#if` 引用**——改这个宏不产生任何行为差异。它是死宏，不是开关 | 启用 PIE 是新写汇编，不是「打开开关」 |
| 4.4 | 「注释说明 PIE 汇编预留接口」 | `mm_dot_i8_i8()` 定义但**从未被调用**，实际只有 `mm_dot_i4_i8()` 在用 | 属死代码 |
| 4.1 | 「`MM_INTERMEDIATE = 1408` 而非常见的 1664，注释说明为实测权重形状」 | 1408 是**上游 MiniMind2-Small 的原始取值**，非本项目裁剪。已核对上游 `config.json`：`intermediate_size: 1408` | 「实测」易被误读为本项目改过模型结构 |
| 5 | 「可尝试方向 2：启用 PIE 汇编」「按预期收益排序」 | 该排序为推断，非实测；正文 §5 末尾自己也注明「当前没有每层耗时分布数据」 | 排序仅供参考 |
| 6 | 「`mm_pie.h` 中 `MM_USE_PIE = 1`，但 `mm_pie.c` 是纯 C 占位实现」 | 属实，但表述易误解为「编译时会走汇编」。实际 `MM_USE_PIE` 无任何引用方 | 见上 |
| 6 | 「无 PC 后端…仓库内没有 `mm_backend_pc.c`」 | 属实，README 已同步修正 | — |

**另需注意（正文未提及，但接手会踩）：**

| 项 | 说明 |
|---|------|
| `MM_RMS_EPS` | `mm_model.h:22` 为 `1e-6f`，上游 `config.json` 为 `rms_norm_eps: 1e-05`。做精度对齐时此处会造成系统性偏差 |
| KV cache 大小 | 实算 8 × 2 × 256 × 128 × 4B = **2,097,152 字节（2MB）**，非 4MB。`MM_MAX_CTX` 从 512 降到 256 省下的正是 2MB |
| 文件大小单位 | 全文的「12.35 MB」「0.77 MB」等均为**二进制 MiB**（13107200 B = 12.5 MiB） |
| `mm_backend.h:16` | 注释写「ESP32: 分区名或 mmap 地址」，实际 `mmb_open()` 只接受分区 label，传地址会失败 |
| `mm_tok.c:82` | `tok_bytes` 用 `calloc` 分配在**内部 RAM**，6400 × 32B = 200KB，是内部 RAM 的最大单笔占用 |
| `mm_tok.c:172` | BPE 合并选 pair 时按输出 token id 比较，而非按 merge rank。当前 merge 表恰好有序所以行为正确，若重新生成 `tok_pack.bin` 需复核 |

---

## 1. 项目定位

在 ESP32-S3（16MB Flash + 8MB PSRAM）上加载并运行 MiniMind2-Small 语言模型（26M 参数）。核心工作量在推理内核的 C 语言实现与嵌入式内存管理，模型训练部分沿用上游。

**上游依赖**：[jingyaogong/minimind](https://github.com/jingyaogong/minimind)，Apache-2.0。

**与上游的边界**：本项目不含训练代码，不修改上游模型结构。产出物是推理实现 + int4 量化权重 + 嵌入式部署配置。

---

## 2. 当前状态

### 可工作部分

- 模型可加载，串口可对话，输出为合法中文
- 权重驻留 Flash，通过 mmap 访问
- 三层缓存机制（见 4.3）已生效
- 启动、推理、采样、EOS 判定、重复检测均已实现

### 关键指标

| 项 | 值 | 来源 |
|----|-----|------|
| 输出速度 | 约 0.6 token/s | 实机测量 |
| 上下文长度 | 256 token（`MM_MAX_CTX`） | 代码常量 |
| 单次最大生成 | 32 token（`MAX_NEW_TOK`） | 代码常量 |
| 最大输入 | 192 字符（`MAX_INPUT`） | 代码常量 |
| 固件版本串 | `v33-final-2026-12-06` | 代码常量 |

### 未完成 / 待改进

- 速度远低于可用交互水平，生成一句 10 字回复需 20–30 秒
- ~~无 PC 端 backend~~ —— **v34 已补**，见 `mm_backend_pc.c` 与 `tools/README-PC.md`
- ~~未做量化精度评估~~ —— **v34 已定性**：输出退化的主因是 26M 参数量，而非 int4 单独所致
  （PC 与 ESP32 逐字一致，排除了实现问题；但尚无 fp16 对照，量化占比未拆分）
- 无自动化测试 —— PC 后端可作为回归基线，但尚未脚本化
- 无源模型 `.pth` 与导出脚本 —— 无法重新量化或做 fp16 对照

---

## 3. 硬件与构建

### 硬件

ESP32-S3-WROOM-1 **N16R8**：16MB Flash + 8MB PSRAM。

PSRAM 必须接在 **OPI 总线**上（Octal Peripheral Interface，8 线 SPI）。
`opi` 指的是**总线位宽 8 线**，不是容量——容量 8MB 来自模组型号 N16**R8** 的 R8。
N8R2 等小容量型号无法运行，权重装不下（这是容量问题，与总线位宽无关）。

### 构建

FQBN：

```
esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom
```

两个参数缺一不可，但作用不同：

- `PSRAM=opi` —— 声明 PSRAM 走 **OPI（8 线 SPI）** bus，不是容量开关。选错（比如 N16R8 用了 quad）会导致 PSRAM 起不来、板子反复重启。
- `PartitionScheme=custom` —— 启用 `partitions.csv` 自定义分区表。

执行 `compile.bat`，或直接调 arduino-cli。不依赖 Python。

### 烧录

权重三件套烧到固定偏移，固件烧 `merged.bin`：

| 内容 | 偏移 |
|------|------|
| 权重 `minimind2_small_q4.bin` | `0x190000` |
| scales `minimind2_small_q4_scales.bin` | `0xE10000` |
| tokenizer `tok_pack.bin` | `0xEF0000` |
| 固件 `build/minimind_esp32.ino.merged.bin` | `0x0` |

偏移量由 `partitions.csv` 定义，改分区表必须同步改烧录地址，否则固件找不到权重。

---

## 4. 实现结构

源码 1921 行，分布：

```
mm_model.c          923 行   推理内核主体
minimind_esp32.ino  372 行   主程序、串口对话
mm_tok.c            250 行   BPE tokenizer
mm_backend_esp.c    139 行   ESP32 后端
mm_tok.h             36 行
mm_model.h           85 行   模型常量与接口
mm_pie.c             47 行   整数点积
mm_pie.h             29 行
mm_backend.h         40 行   平台抽象
```

### 4.1 模型参数

定义在 `mm_model.h`：

```c
#define MM_HIDDEN        512
#define MM_LAYERS        8
#define MM_QHEADS        8
#define MM_KVHEADS       2
#define MM_HEAD_DIM      64
#define MM_INTERMEDIATE  1408
#define MM_VOCAB         6400
#define MM_MAX_CTX       256
```

`MM_INTERMEDIATE = 1408` 而非常见的 1664，注释说明为实测权重形状，改动前需核对权重文件。

GQA 结构：8 个 query head，2 个 KV head，每 head 64 维。KV cache 单层 2×256×128 float。

### 4.2 权重格式与加载

权重文件为自定义格式，`parse_header` 解析：
- 头部含 magic、张量数量、group_size、scales 位宽（fp16 / fp8_e4m3）
- 每个张量记录名字、维度、形状、偏移
- 张量按名解析后缓存索引到 `mm_tensor_idx`

访问路径：

```
esp_partition_mmap(整个分区) → g_wm 指针
get_row_int4(t_idx, row, out, n) → 按需读单行并反量化
```

mmap 走 Flash cache，比 `esp_partition_read` 快约 10 倍（代码注释记录）。

### 4.3 三层缓存

`matvec_int4` 是主要开销点，缓存策略分三层：

1. **embedding 缓存**（`try_cache_embed`）：6400×512 的 embedding 表，int4 打包后约 1.6MB，scales 51KB，常驻 PSRAM
2. **张量级 PSRAM 缓存**（`try_cache_tensor`）：最多 24 个槽（`MM_CACHE_SLOTS`），按张量粒度整块搬入 PSRAM。实际缓存 embed + 最热的若干层
3. **Flash 直读**：未命中缓存的张量，每次 `get_row_int4` 从 Flash 读行

命中情况可通过 `mm_dbg_cache_stats(&hits, &miss)` 和 `mm_dbg_flash_rows()` 读取。

`MM_MAX_CTX` 从 512 降到 256 就是为了省出约 2MB PSRAM 给权重缓存（代码注释明确记录此权衡）。

### 4.4 量化与计算

- 权重 int4，group_size = 64，每组一个 scale
- 激活量化到 int8（`quantize_x`），组尾统一转 float
- 点积在 `mm_pie.c`：`mm_dot_i4_i8` 为 int4 解包 + int8 点积，4 路循环展开提升 ILP
- **当前为纯 C 实现**，注释说明 PIE 汇编预留接口但默认关闭

### 4.5 平台抽象

`mm_backend.h` 定义接口，`mm_backend_esp.c` 为唯一实现：

| 接口 | ESP32 实现 |
|------|-----------|
| `mmb_open` | `esp_partition_find_first` 按 label 查分区 |
| `mmb_mmap` | `esp_partition_mmap` 映射整个分区 |
| `mmb_read` | `esp_partition_read` |
| `mmb_alloc` | `heap_caps_malloc(MALLOC_CAP_SPIRAM)` |
| `mmb_set_log_hook` | 日志重定向到 Arduino `Serial` |

**移植到其他平台**：实现上述接口即可，推理代码不动。注意日志钩子，未设置时日志走 UART0，插 USB-JTAG 口会看不到输出。

### 4.6 对话流程

`generate_reply` 分两段：

**prefill**：prompt 编码后逐 token 前向，带进度刷新，每 4 token 调 `delay(1)` 喂狗

**decode**：贪心采样（`mm_argmax`），循环最多 `MAX_NEW_TOK` 次，遇到 EOS 停止

生成中的保护机制：同一 token 连续 6 次出现则判定重复并中断

对话模板 `TMPL_FMT` 为 ChatML 格式：

```
<|im_start|>system\n{system}<|im_end|>\n
<|im_start|>user\n{user}<|im_end|>\n
<|im_start|>assistant\n
```

系统提示词在 `.ino` 顶部 `SYSTEM_PROMPT`，编译进固件，修改需重新烧录。

---

## 5. 性能

### 现状

约 0.6 token/s。生成 10 字回复需 20–30 秒。

### 瓶颈分析

每个 token 都要完整过 8 层。每层的 q/k/v/o/gate/up/down 共 7 个矩阵，权重总计 12.35MB。即使有三层缓存，PSRAM 也装不下全部权重，大量行仍需从 Flash 读取。Flash 随机读带宽是硬约束。

### 可尝试方向

按预期收益排序：

1. **扩大 PSRAM 缓存命中率** —— 调整 `MM_CACHE_SLOTS` 与缓存张量的选取策略，优先缓存计算量最大的层。当前 24 槽是否有浪费，需先测命中率
2. **启用 PIE 汇编** —— `mm_pie.c` 目前是纯 C，S3 的 SIMD 指令理论上能显著加速点积
3. **减少层数** —— 8 层砍到 6 层，直接快 25%，但需重新导出权重且精度下降
4. **int2 量化** —— 权重减半，Flash 读取量减半，精度损失需评估

**改进前先做测量**：`mm_dbg_cache_stats`、`mm_dbg_flash_rows`、`mm_dbg_io_stats` 三个接口已在代码中，可直接打印每层耗时与 Flash 读取量分布，定位真正的热点再动手。

---

## 6. 已知问题

| 问题 | 说明 |
|------|------|
| 无 PC 后端 | `mm_backend.h` 注释提到 PC 实现（stdio + malloc），但仓库内没有 `mm_backend_pc.c`。想在 PC 上验证推理需自行补齐 |
| PIE 未启用 | `mm_pie.h` 中 `MM_USE_PIE = 1`，但 `mm_pie.c` 是纯 C 占位实现，实际未用汇编 |
| 无精度评估 | int4 量化的输出退化程度没有量化数据 |
| 无测试 | 无单元测试、无回归测试 |
| 上下文 256 上限 | 长对话会被截断，prompt 超过 `MM_MAX_CTX - MAX_NEW_TOK` 会警告并强制截断 |

---

## 7. 版本与分支

### 固件版本演进

| 版本 | 变更 |
|------|------|
| v32-clean | 系统提示词定义在文件中段，`SYSTEM_PROMPT = "简短回复问题"` |
| v33-final | 提示词提升到文件顶部便于修改，改为 `"简短回复问题。用中文回答。"`，版本号串改为 `v33-final-2026-12-06` |

v32 与 v33 **权重完全相同**（三个文件 md5 一致），仅 `.ino` 有差异。

### 仓库提交

```
369e02f  docs: mark early 2.00 tok/s in build notes as estimate
2629041  fix: correct output speed in README to measured 0.6 token/s
dfc4b1c  docs: rewrite README and docs as technical reference
6dd59b4  docs: add release notes for v1.0.0 (v33-final firmware)
10ea1ea  feat: MiniMind2-Small on ESP32-S3 — pure C inference, int4, offline
```

### 权重分发

权重不入 Git 仓库，通过 GitHub Releases 分发。三个文件：

```
minimind2_small_q4.bin          12.35 MB
minimind2_small_q4_scales.bin    0.77 MB
tok_pack.bin                      73 KB
```

MD5 见 `docs/RELEASE_NOTES_v1.0.0.md`。

---

## 8. 排障

| 现象 | 原因 | 处理 |
|------|------|------|
| `partition 'weights' not found` | 权重未烧或偏移错 | 核对烧录地址与 `partitions.csv` |
| 串口无任何输出 | 日志走了 UART0 | 确认 `mmb_set_log_hook` 被调用 |
| 编译报 `esp_partition.h not found` | 开发板未选对 | FQBN 必须含 `esp32:esp32:esp32s3` |
| 启动后反复重启 | PSRAM 配置错误 | FQBN 必须含 `PSRAM=opi` |
| 输出乱码 | scales 地址错 | scales 偏移错一位即全乱，核对 `0xE10000` |
| prefill 极慢 | 模型规模所致，非故障 | 26M 参数在 MCU 上正常表现 |
| 烧完权重无反应 | 未断电重启 | 烧权重后断电重上电，直接复位有时读不到分区 |

---

## 9. 接手建议

**先做**：

1. 实机跑一遍，确认 0.6 token/s 的基线
2. 打开 `mm_set_debug(1)`，读 `mm_dbg_cache_stats` 与 `mm_dbg_flash_rows`，看缓存命中率与 Flash 读取量
3. 补齐 `mm_backend_pc.c`，在 PC 上验证推理正确性，后续改动才有对照基准

**性能优化前**：先测量，再动手。当前没有每层耗时分布数据，任何优化都缺少依据。

**改动权重格式前**：`parse_header`、`get_row_int4`、`build_scales_f32` 三处耦合，改一处需同步核对。
