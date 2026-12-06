# v35 双核流水线：实测失败记录

## 结论

**双核预读流水线未能提速，反而变慢。建议回退 v34。**

| 版本 | decode 速度 | 每 token 耗时 |
|------|------------|--------------|
| v34 基线 | **0.62 tok/s** | 1613 ms |
| v35 双核流水线 | **0.53 tok/s** | 1887 ms |

三次迭代，所有已知 bug 修复后仍是这个结果（详见下表），因此判定为**架构性问题**。

## 三次迭代记录

| 版本 | 修复项 | decode 速度 |
|------|--------|------------|
| v35-a | — | 0.52 tok/s |
| v35-b | 修正 scales f32 大小（3584→1576KB）、恢复 8 个缓存 | 0.55 tok/s |
| v35-c | 调整预读槽分配顺序，使其落在 PSRAM 而非内部 RAM | 0.53 tok/s |

修复项全部生效（日志可验证：`cached 8 tensors`、`released batch buffers before prefetch`、
`[pf] ready: 4 slots x 48KB on core 0`、无 `PSRAM alloc failed`），但速度始终未超过 v34。

## 失败原因分析

### 1. mmap 路径本来就是零拷贝，流水线反而增加了一次复制

v34 的取数路径：

```c
batch_w = g_wm + t->offset + base * n_packed;   // 直接给 Flash mmap 指针
for (r = 0; r < cnt; r++) {                     // 读时触发 cache fill
    ...解包 + 乘加...
}
```

没有任何 memcpy，Flash cache 由硬件自动管理。

v35 的取数路径：

```c
Core0: memcpy(slot, g_wm + offset, 48KB);       // ← 多出来的复制
Core1: batch_w = slot->w;                        // 再从 PSRAM 读一遍
```

**数据被搬了两遍**（Flash→PSRAM→寄存器），而 v34 只搬一遍（Flash→寄存器）。

### 2. 批次粒度从 2048 行降到 192 行

预读槽 48KB 限制了每批行数：

```
n_packed = 256 (embed/qkv)  → 48KB / 256 = 192 行/批
n_packed = 704 (down_proj)  → 48KB / 704 =  69 行/批
```

而 v34 的 batch 缓冲是 512KB，一次能装 2048 行（qkv）或 743 行（down_proj）。

批次数量增加约 10 倍，`mmpf_submit`/`mmpf_wait` 的调用次数同比增加。

### 3. 两核争用共享的 Flash cache

ESP32-S3 的 Flash cache 是双核共享的。Core 0 在做 48KB 顺序 memcpy 时，
会持续冲击 Core 1 正在使用的 cache line。

原本 v34 是 Core 1 独占 cache，访问模式友好；v35 引入 Core 0 后反而互相干扰。

## 教训

1. **优化前先确认原路径是否已经最优**。`esp_partition_mmap` + Flash cache 的组合，
   在顺序扫描场景下已经接近硬件上限；人为分批复制是倒退。

2. **"IO 与计算重叠" 的前提是两者真的分离**。这里 IO 本身就是 memcpy，
   与计算争用同一条内存总线，谈不上重叠。

3. **理论估算不可替代实测**。本鱼估算 `max(922, 691) = 922ms`（1.08 tok/s），
   实际 1887ms。估算忽略了 memcpy 成本、批次碎片化、cache 争用三项。

## 保留的价值

虽然提速失败，v35 分支仍留下了以下成果：

| 成果 | 说明 |
|------|------|
| `g_row_bytes` 越界修复 | 原为 1024B，int8/fp16 行需 1408/2816B，已修复 |
| `build_scales_f32` 大小修复 | 原用分区大小（3584KB），应为实际数据（1576KB），省 2MB PSRAM |
| matvec scale 索引修复 | 三处路径用批内行号而非全局行号，分批时必错 |
| PC 后端 | `mm_backend_pc.c` + `tools/mm_pc_main.c`，可离线验证 |
| 量化精度报告 | `QUANTIZATION_REPORT.md`，int8 几乎无损（cos>0.9995） |

**其中前三项是真 bug，影响 v34 本身**，应合入主线。

## 建议

1. 回退到 v34 作为发布版本
2. 把上述三项 bug 修复 cherry-pick 到 v34
3. 双核方向暂时关闭；若将来 PSRAM 加大到 16MB 可缓存全部权重，
   则不再需要 Flash 流水线，问题自然消失
