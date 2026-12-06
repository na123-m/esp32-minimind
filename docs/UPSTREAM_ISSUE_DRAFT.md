## What this is

A port of **MiniMind2-Small** (26M parameters) to the ESP32-S3 microcontroller.
It runs fully offline on a $5-class MCU: 16MB Flash + 8MB PSRAM, no host PC, no network.

* Repository: https://github.com/na123-m/esp32-minimind
* Prebuilt weights: https://github.com/na123-m/esp32-minimind/releases/tag/v1.0.0
* Target model: https://huggingface.co/jingyaogong/MiniMind2-Small

## What was added

The inference kernel is an independent C implementation — it does **not** copy or port the upstream Python code:

* `mm_model.c` — forward pass (RMSNorm, GQA attention, SwiGLU FFN, RoPE)
* `mm_tok.c` — ByteLevel-BPE tokenizer in C
* `mm_pie.c` — integer dot products (int4 unpack × int8 activation)
* `mm_backend_esp.c` — ESP32 backend via `esp_partition` + mmap
* `minimind_esp32.ino` — Arduino entry point and serial chat loop
* `partitions.csv` — custom 16MB flash layout

Weights are quantized to int4 (group_size=64) offline and live in a Flash partition,
read on demand through `esp_partition_mmap()` rather than loaded into RAM.
A three-tier PSRAM cache (embedding / hot tensors / Flash) keeps the hottest data resident.

**Model structure was not modified** — all hyperparameters match the upstream `config.json` exactly
(`hidden_size=512`, `intermediate_size=1408`, `num_layers=8`, `q_heads=8`, `kv_heads=2`, `head_dim=64`, `vocab=6400`).

## Measured performance

| | |
|---|---|
| Throughput | ~0.6 token/s |
| Context | 256 tokens |
| Max generation | 32 tokens per turn |
| Hardware | ESP32-S3-WROOM-1 N16R8 @ 240MHz, 8MB PSRAM over OPI (8-bit SPI) bus |

A 10-character Chinese reply takes roughly 20–30 seconds. Slow, but it is a real 26M LLM
producing coherent output on a microcontroller with no host machine attached.

## Sample output

```
You> 你好
>>> 您好！我是来自AI的聊天机器人
```

## Relationship to upstream

This is an **independent project**, shared here as a showcase only.
I am **not requesting a merge**, and I am not proposing changes to the upstream repository.
The upstream training code was not modified. License is Apache-2.0, inherited from upstream;
code/weight attribution is documented in the repository's `NOTICE` file.

If this kind of embedded demo is not the sort of thing you want in the issue tracker,
please feel free to close it — no offence taken. I mainly wanted to let you know it exists.
