#!/usr/bin/env python3
"""export_mmq1.py —— 把 MiniMind2 PyTorch 权重导出为 MMQ1 格式

MMQ1 是本项目自定义的量化权重容器，格式定义见 mm_model.c 的 parse_header()。

用法：
    python export_mmq1.py full_sft_512.pth -o out_prefix \
        [--precision int4|int8|fp16] [--group 64] [--scales fp16|fp8]

产出：
    <out_prefix>.bin           权重（int4 打包 / int8 / fp16）
    <out_prefix>_scales.bin    量化 scales（仅 int4/int8 有）

格式（小端）：
    头 12 字节      magic "MMQ1" | n_tensors u32 | meta_len u32
    meta json       UTF-8，meta_len 字节
    张量描述        每张量：
                     name_len u16 | name | ndim u8 | shape[ndim] u32 ×ndim
                     dtype_size u8 | offset u64 | nbytes u64
    数据区          按 offset 排列

dtype_size 约定（与 mm_model.c 一致）：
    1 = int4 打包（每字节 2 个值，低半字节在前）
    4 = fp32（1D 的 RMSNorm 用这个）
    （int8 用 2，需配合 meta 里的 flags）
"""

import argparse
import json
import struct
import sys

import torch


# ---------- 量化 ----------

def quantize_int4(w: torch.Tensor, group: int):
    """返回 (打包后的 uint8 字节, scales float32)

    布局：按行量化，每行内每 group 个元素共享一个 scale。
    scale = max(|w_group|) / 7   （int4 有符号范围 -8..7，用 7 对齐正值）
    打包：两个值挤一个字节，低半字节是偶数下标，高半字节是奇数下标。
    """
    M, N = w.shape
    ng = (N + group - 1) // group
    scales = torch.zeros(M, ng, dtype=torch.float32)
    packed = torch.zeros(M, N // 2, dtype=torch.uint8)

    wf = w.float()
    for g in range(ng):
        lo = g * group
        hi = min(lo + group, N)
        blk = wf[:, lo:hi]
        amax = blk.abs().amax(dim=1)
        amax = torch.where(amax == 0, torch.ones_like(amax), amax)
        s = amax / 7.0
        scales[:, g] = s

        q = (blk / s.unsqueeze(1)).round().clamp(-8, 7).to(torch.int8)
        # 打包到 packed（只处理偶数对齐的 group）
        for i in range(0, hi - lo, 2):
            n0 = lo + i
            n1 = n0 + 1
            v0 = q[:, i].to(torch.int32) & 0x0F
            v1 = (q[:, i + 1].to(torch.int32) & 0x0F) if (i + 1 < hi - lo) else torch.zeros(M, dtype=torch.int32)
            packed[:, n0 // 2] = (v0 | (v1 << 4)).to(torch.uint8)

    return packed.contiguous(), scales.contiguous()


def quantize_int8(w: torch.Tensor, group: int):
    M, N = w.shape
    ng = (N + group - 1) // group
    scales = torch.zeros(M, ng, dtype=torch.float32)
    out = torch.zeros(M, N, dtype=torch.int8)
    wf = w.float()
    for g in range(ng):
        lo = g * group
        hi = min(lo + group, N)
        blk = wf[:, lo:hi]
        amax = blk.abs().amax(dim=1)
        amax = torch.where(amax == 0, torch.ones_like(amax), amax)
        s = amax / 127.0
        scales[:, g] = s
        out[:, lo:hi] = (blk / s.unsqueeze(1)).round().clamp(-127, 127).to(torch.int8)
    return out, scales


def f32_to_fp16_bytes(t: torch.Tensor) -> bytes:
    return t.to(torch.float16).numpy().tobytes()


def f32_to_fp8_e4m3_bytes(t: torch.Tensor) -> bytes:
    """fp8_e4m3：手写转换，避免依赖 torch 的 float8 支持"""
    t = t.float().numpy()
    out = bytearray()
    for v in t.ravel():
        sign = 1 if v < 0 else 0
        a = abs(float(v))
        if a == 0:
            out.append(0)
            continue
        import math
        e = math.floor(math.log2(a))
        # e4m3: bias 7, 指数范围 -6..8, 尾数 3 位
        e = max(-6, min(8, e))
        m = int(round((a / (2.0 ** e) - 1.0) * 8))
        if m >= 8:
            m = 0
            e += 1
            if e > 8:
                e, m = 8, 6
        packed = ((sign & 1) << 7) | ((e + 7) & 0x0F) << 3 | (m & 0x07)
        out.append(packed & 0xFF)
    return bytes(out)


# ---------- 主流程 ----------

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src', help='PyTorch 权重 (.pth)')
    ap.add_argument('-o', '--out', required=True, help='输出前缀')
    ap.add_argument('--precision', choices=['int4', 'int8', 'fp16'], default='int4')
    ap.add_argument('--group', type=int, default=64)
    ap.add_argument('--scales', choices=['fp16', 'fp8'], default='fp16')
    args = ap.parse_args()

    sd = torch.load(args.src, map_location='cpu', weights_only=True)
    print(f'加载 {args.src}: {len(sd)} 个张量', file=sys.stderr)

    # ---- 张量筛选与排序 ----
    # 推理内核按名字索取；导出顺序需与 scales 累加顺序一致
    # 规则（与 mm_model.c 的 parse_header 对齐）：
    #   只有 ndim==2 且量化过（dtype_size==1 或 2）的张量带 scales
    names = list(sd.keys())
    # 1D 的 norm 权重放最后，2D 的按名字排序保证可复现
    two_d = sorted([n for n in names if sd[n].dim() == 2])
    one_d = sorted([n for n in names if sd[n].dim() == 1])
    others = sorted([n for n in names if sd[n].dim() not in (1, 2)])
    order = two_d + one_d + others

    # ---- 构建 meta ----
    meta = {
        "model": "MiniMind2-Small (transformers)",
        "hidden_size": 512,
        "num_hidden_layers": 8,
        "num_attention_heads": 8,
        "num_key_value_heads": 2,
        "head_dim": 64,
        "intermediate_size": 1408,
        "vocab_size": 6400,
        "max_position_embeddings": 32768,
        "rms_norm_eps": 1e-06,
        "rope_theta": 1000000.0,
        "tie_word_embeddings": True,
        "group_size": args.group,
        "scales_dtype": "fp8_e4m3" if args.scales == 'fp8' else "fp16",
        "precision": args.precision,
        "source": args.src,
        "note": "lm_head 与 embed_tokens 共享，未单独导出",
    }
    meta_bytes = json.dumps(meta, ensure_ascii=False, separators=(',', ':')).encode('utf-8')

    # ---- 量化并收集 ----
    blobs = []          # (name, shape, dtype_size, data_bytes, scales_bytes)
    sc_cursor = 0
    scales_all = bytearray()

    for n in order:
        w = sd[n]
        if n == 'lm_head.weight':
            print(f'  跳过 {n}（与 embed 共享）', file=sys.stderr)
            continue

        if w.dim() == 1:
            # RMSNorm：fp32 原样存
            data = w.float().numpy().tobytes()
            blobs.append((n, tuple(w.shape), 4, data, b''))
            continue

        if w.dim() != 2:
            print(f'  跳过 {n}（ndim={w.dim()}）', file=sys.stderr)
            continue

        if args.precision == 'fp16':
            # 不量化，直接 fp16 存；dtype_size 用 4 表示 fp32 语义不符
            # 这里保持与 int4 相同的描述结构，但数据是原始 fp16，
            # 由 meta.precision 区分。dtype_size 仍标 1 会误导，
            # 因此 fp16 模式单独用 dtype_size=3 标记。
            data = w.to(torch.float16).numpy().tobytes()
            blobs.append((n, tuple(w.shape), 3, data, b''))
        elif args.precision == 'int8':
            q, s = quantize_int8(w, args.group)
            data = q.numpy().tobytes()
            sb = f32_to_fp8_e4m3_bytes(s) if args.scales == 'fp8' else f32_to_fp16_bytes(s)
            # int8 不打包，shape 记原始宽度
            blobs.append((n, tuple(w.shape), 2, data, sb))
        else:  # int4
            q, s = quantize_int4(w, args.group)
            data = q.numpy().tobytes()
            sb = f32_to_fp8_e4m3_bytes(s) if args.scales == 'fp8' else f32_to_fp16_bytes(s)
            # 关键：int4 打包后每行只有 N/2 字节。
            # 内核的 get_row_int4 与 matvec_int4 都按
            #     n_packed = shape[1];  assert n_packed*2 == n_orig
            # 来校验，因此 shape[1] 必须记打包后的宽度 N//2，不是原始 N。
            blobs.append((n, (w.shape[0], w.shape[1] // 2), 1, data, sb))

    # ---- 计算 offset ----
    # 张量描述：name_len u16 + name + ndim u8 + shape u32*n + dtype_size u8 + offset u64 + nbytes u64
    desc_size = 0
    for n, shape, dts, data, sb in blobs:
        nb = n.encode('utf-8')
        desc_size += 2 + len(nb) + 1 + 4 * len(shape) + 1 + 8 + 8

    data_start = 12 + len(meta_bytes) + desc_size
    data_start = (data_start + 15) & ~15   # 16 字节对齐

    offsets = []
    cur = data_start
    for n, shape, dts, data, sb in blobs:
        cur = (cur + 15) & ~15
        offsets.append(cur)
        cur += len(data)
    total = cur

    # ---- 写文件 ----
    buf = bytearray(total)
    struct.pack_into('<4sII', buf, 0, b'MMQ1', len(blobs), len(meta_bytes))
    buf[12:12 + len(meta_bytes)] = meta_bytes

    p = 12 + len(meta_bytes)
    for (n, shape, dts, data, sb), off in zip(blobs, offsets):
        nb = n.encode('utf-8')
        struct.pack_into('<H', buf, p, len(nb)); p += 2
        buf[p:p + len(nb)] = nb; p += len(nb)
        buf[p] = len(shape); p += 1
        for d in shape:
            struct.pack_into('<I', buf, p, d); p += 4
        buf[p] = dts; p += 1
        struct.pack_into('<QQ', buf, p, off, len(data)); p += 16

    for (n, shape, dts, data, sb), off in zip(blobs, offsets):
        buf[off:off + len(data)] = data

    out_w = args.out + '.bin'
    with open(out_w, 'wb') as f:
        f.write(buf)

    print()
    print(f'张量: {len(blobs)}   描述区: {desc_size} B   meta: {len(meta_bytes)} B')
    print(f'权重: {out_w}  {len(buf):,} B ({len(buf)/1024/1024:.2f} MiB)')

    if args.precision in ('int4', 'int8'):
        # scales 按张量顺序拼接
        sc = bytearray()
        for n, shape, dts, data, sb in blobs:
            sc.extend(sb)
        out_s = args.out + '_scales.bin'
        with open(out_s, 'wb') as f:
            f.write(sc)
        print(f'scales: {out_s}  {len(sc):,} B ({len(sc)/1024/1024:.2f} MiB)')
        print(f'  bit/参数: {(len(buf)+len(sc))*8/25_829_888:.3f}')

    print()
    print('注意: 推理内核按名字查张量，顺序不影响正确性；')
    print('      但 scales 的累加顺序必须与写入顺序一致，已保证。')


if __name__ == '__main__':
    main()
