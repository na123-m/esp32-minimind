// mm_pie.c —— 整数化点积 (先做纯 C, PIE 汇编留接口但默认关闭)
//
// 分析: S3 上 (float)lo 是 cvt.s32.f32, 约 2-3 周期, 加上 mul.s 1 周期
//       512 元素 x 4 周期 = 2048 周期/行, 是主要开销之一
// 方案: 全程 int32 累加 (int8 x int8 用 mull 单周期), 组尾一次性转 float
//       避免每个元素都做 int->float 转换

#include "mm_pie.h"
#include <string.h>

// ---- int8 x int8 点积 (纯 C, 编译器会生成 mull) ----
int32_t mm_dot_i8_i8(const int8_t *a, const int8_t *b, int n) {
    int32_t acc0 = 0, acc1 = 0, acc2 = 0, acc3 = 0;
    int i = 0;
    // 4 路展开, 提升 ILP
    for (; i + 4 <= n; i += 4) {
        acc0 += (int32_t)a[i    ] * (int32_t)b[i    ];
        acc1 += (int32_t)a[i + 1] * (int32_t)b[i + 1];
        acc2 += (int32_t)a[i + 2] * (int32_t)b[i + 2];
        acc3 += (int32_t)a[i + 3] * (int32_t)b[i + 3];
    }
    for (; i < n; i++) acc0 += (int32_t)a[i] * (int32_t)b[i];
    return acc0 + acc1 + acc2 + acc3;
}

// ---- int4(打包) x int8 点积 ----
int32_t mm_dot_i4_i8(const uint8_t *w_packed, const int8_t *x, int n) {
    int32_t acc0 = 0, acc1 = 0;
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        uint8_t b0 = w_packed[(i    ) >> 1];
        uint8_t b1 = w_packed[(i + 2) >> 1];
        int v0 = (b0 & 0x0F);       if (v0 >= 8) v0 -= 16;
        int v1 = ((b0 >> 4) & 0x0F); if (v1 >= 8) v1 -= 16;
        int v2 = (b1 & 0x0F);       if (v2 >= 8) v2 -= 16;
        int v3 = ((b1 >> 4) & 0x0F); if (v3 >= 8) v3 -= 16;
        acc0 += v0 * (int32_t)x[i    ] + v1 * (int32_t)x[i + 1];
        acc1 += v2 * (int32_t)x[i + 2] + v3 * (int32_t)x[i + 3];
    }
    for (; i < n; i++) {
        uint8_t by = w_packed[i >> 1];
        int v = (i & 1) ? ((by >> 4) & 0x0F) : (by & 0x0F);
        if (v >= 8) v -= 16;
        acc0 += v * (int32_t)x[i];
    }
    return acc0 + acc1;
}
