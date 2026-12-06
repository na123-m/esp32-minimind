# PC 端验证后端

在 PC 上运行**与固件完全相同的推理代码**，用于：

- 验证推理实现是否正确（与 PyTorch 对拍）
- 在新改动上做回归测试，不必反复烧板子
- 快速试验采样参数、系统提示词

PC 端与 ESP32 端共用 `mm_model.c` / `mm_pie.c` / `mm_tok.c`，
平台差异只在 `mm_backend_*.c` 这一层。

## 编译

```bash
gcc -O2 -std=c11 -I. \
    tools/pc/mm_backend_pc.c mm_model.c mm_pie.c mm_tok.c mm_prefetch.c \
    tools/mm_pc_main.c -o build/mm_pc -lm

注意 `mm_backend_pc.c` 放在 `tools/pc/` 而不是项目根目录 ——
arduino-cli 会编译 sketch 根目录下所有 .c 文件，若把 PC 后端放在那里，
会与 `mm_backend_esp.c` 的符号冲突。
```

不需要额外依赖（只用 libc + libm）。

## 用法

```bash
./build/mm_pc <weights.bin> <scales.bin> <tok_pack.bin> "<prompt>" [options]
```

| 选项 | 说明 |
|------|------|
| `--raw` | 不套 ChatML 模板，直接编码 prompt |
| `--dump-topk N` | 打印 logits top-N（默认 5）|
| `--decode N` | 生成 N 个 token（默认 0，只做 prefill）|
| `--temp T` | 采样温度。0 = 贪心（默认）|
| `--topk K` | 采样候选数，0 = 全词表 |
| `--seed S` | 随机种子，默认 12345（便于复现）|

## 输出格式

stdout 是机器可读的数值，stderr 是日志。便于重定向后脚本处理：

```
TOKENS 33
IDS 1 85 736 201 ...
LOGITS_STATS n=6400 min=-16.015100 max=12.200073 mean=-2.267422
TOP1 id=  404 logit=12.200073 tok=要
TOP2 id=  803 logit=11.085608 tok=您
LOGITS_FULL 0.123456 -0.234567 ...   # 全 6400 个
GEN_START
GEN tok=404 要
GEN_END
```

## 示例

```bash
# 只做 prefill，看 top-5
./build/mm_pc release-assets/minimind2_small_q4.bin \
              release-assets/minimind2_small_q4_scales.bin \
              release-assets/tok_pack.bin "1+1等于几"

# 贪心生成 32 token
./build/mm_pc ... "1+1等于几" --decode 32 --dump-topk 0

# 温度采样（0.7，实测比贪心好）
./build/mm_pc ... "1+1等于几" --decode 32 --temp 0.7 --topk 40 --dump-topk 0
```

## 已验证结论

用 PC 后端跑出的输出与 ESP32 实测**逐字一致**，证明：

- 推理内核在两个平台上行为等价
- 固件移植没有引入数值偏差
- 输出质量受限于**参数量（26M）与 int4 量化**，而非实现 bug

同时也定位到：贪心采样（temp=0）容易卡进短语循环，`temp=0.7` 明显改善但仍无法完成算术推理。

## 注意

`mm_backend_pc.c` 把整个权重文件读进内存（`mmb_mmap` 返回堆指针）。
这是刻意的——它与 ESP32 的 `esp_partition_mmap` 语义等价：都是随机访问、
无需解析。区别只在数据来源，不影响推理结果。
