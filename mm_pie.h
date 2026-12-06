// mm_pie.h —— ESP32-S3 PIE (SIMD) 加速的 int8 点积
// 只在 ARDUINO_ARCH_ESP32 && CONFIG_IDF_TARGET_ESP32S3 时启用
#ifndef MM_PIE_H
#define MM_PIE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 开关: 1=用 PIE 汇编, 0=纯 C 回退 (出问题改这里)
#ifndef MM_USE_PIE
#define MM_USE_PIE 1
#endif

// int8 x int8 点积, 返回 int32 累加和
// a, b 各 n 个 int8; n 必须是 16 的倍数
int32_t mm_dot_i8_i8(const int8_t *a, const int8_t *b, int n);

// int4(打包,u8) x int8 点积: 先从 int4 解出 int8 再乘
// w: 打包的 int4 (n/2 字节), x: int8 向量 (n 个), 返回 int32
int32_t mm_dot_i4_i8(const uint8_t *w_packed, const int8_t *x, int n);

#ifdef __cplusplus
}
#endif

#endif // MM_PIE_H
