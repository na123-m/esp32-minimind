// minimind_esp32.ino —— MiniMind2-Small (26M) 在 ESP32-S3 上跑
//
// 编译用 Arduino ESP32 核心（arduino-cli），不需要 Python。
// FQBN: esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom
//
// 前提：权重已烧到三个自定义分区（weights/scales/tokpack），见 partitions.csv。
//       partitions.csv 必须放在本 sketch 目录下，编译时会被自动采用。

// ============================================================================
// ★★★ 系统提示词 —— 想改它, 只改下面这一行就行 ★★★
// ============================================================================
static const char *SYSTEM_PROMPT =
    "简短回复问题。用中文回答。";
// 其他可用写法示例:
//   "简短回复问题。用中文回答。"
//   "你是友好的助手, 用中文简短回答。"
//   "用中文回答, 不超过20个字。"
// ============================================================================

#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>

#include "mm_model.h"
#include "mm_tok.h"
#include "mm_backend.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"

// UART0 显式实例 (GPIO43=TX, GPIO44=RX), 全版本 Arduino-ESP32 通用
static HardwareSerial Uart0Serial(0);

// 输出口选择: 0=USB CDC(Serial), 1=UART0(Uart0Serial)
// 动态: 哪个口收到输入, 就只回到那个口 (避免重复 + 避免看不到)
static volatile int g_out_port = 0;
static volatile int g_last_active = 0;   // 最后收到数据的口

static inline void out_str(const char *s) {
    if (g_out_port <= 0) Serial.print(s);
    if (g_out_port != 0) Uart0Serial.print(s);
}
static inline void out_char(char c) {
    if (g_out_port <= 0) Serial.print(c);
    if (g_out_port != 0) Uart0Serial.print(c);
}

// 日志统一走 out_str
static void log_to_serial(const char *msg) { out_str(msg); }

// 清上一行并回到行首 (ANSI 转义 + CR, 兼容不支持 ANSI 的串口)
static void clear_prev_line(void) {
    // "\r\x1b[K" = 回车 + 清除到行尾; 部分工具不认 ANSI 时退化为纯 \r 覆盖
    if (g_out_port <= 0) { Serial.print("\r\x1b[K"); }
    if (g_out_port != 0) { Uart0Serial.print("\r\x1b[K"); }
}
static void clear_prev_line_cr(void) {
    // 纯 CR 方案 (不支持 ANSI 时用): 回到行首, 覆盖写
    if (g_out_port <= 0) Serial.print("\r");
    if (g_out_port != 0) Uart0Serial.print("\r");
}

// UTF-8 安全输出: 累积字节, 只发出完整的 UTF-8 序列
// 解决 token 边界切断多字节汉字导致的 '?' 乱码
static uint8_t g_u8buf[8];
static int     g_u8len = 0;

static int u8_seq_len(uint8_t b) {
    if (b < 0x80) return 1;
    if ((b & 0xE0) == 0xC0) return 2;
    if ((b & 0xF0) == 0xE0) return 3;
    if ((b & 0xF8) == 0xF0) return 4;
    return 0;   // 非法首字节
}

// 喂一个字节; 完整序列则发出, 否则暂存
static void feed_utf8(uint8_t b) {
    if (g_u8len == 0) {
        int n = u8_seq_len(b);
        if (n == 1) { out_char((char)b); return; }       // ASCII 直接发
        if (n == 0) { out_char('?'); return; }            // 非法字节
        g_u8buf[0] = b; g_u8len = 1;                      // 多字节首字节, 暂存
        return;
    }
    // 续字节必须是 10xxxxxx
    if ((b & 0xC0) != 0x80) {
        // 序列损坏: 丢弃旧的, 重新开始
        g_u8len = 0;
        feed_utf8(b);
        return;
    }
    g_u8buf[g_u8len++] = b;
    int need = u8_seq_len(g_u8buf[0]);
    if (g_u8len >= need) {
        for (int i = 0; i < g_u8len; i++) out_char((char)g_u8buf[i]);
        g_u8len = 0;
    }
}

// 把一串字节按 UTF-8 安全输出
static void feed_bytes(const char *s, int n) {
    for (int i = 0; i < n; i++) feed_utf8((uint8_t)s[i]);
}

static void dual_println(const char *s) {
    out_str(s);
    out_char('\n');
}
static void dual_printf(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    out_str(buf);
}

// ---------------- 全局 ----------------
static mm_ctx  g_ctx;
static mm_tok *g_tok = NULL;

// BOOT 键 (GPIO0): 按下触发一次生成, 完全绕开串口输入
#define BOOT_BTN_PIN 0

// 固件版本号 (每次改代码都要更新, 便于确认烧的是哪版)
#define MM_FW_VERSION  "v34.1-2026-12-06"

// ---- 采样配置 ----
// 贪心 (temp=0) 在 26M 模型上容易卡进短语循环且出不来; 实测 0.7 明显更好。
// 设 0 可退回纯贪心以复现旧行为。
#define MM_TEMPERATURE  0.70f
#define MM_TOPK         40
// 重复检测: 检测最近窗口内 n-gram 的重复次数
// 旧版只抓"同一 token 连续 6 次", 抓不到"数学家/公式/几个"这种短语循环。
#define MM_REPEAT_WINDOW   48    // 回看窗口 (token 数)
#define MM_REPEAT_NGRAM    3     // 检测的 n-gram 长度
#define MM_REPEAT_MAXHIT   3     // 同一 n-gram 出现 >= 此次数即判定循环

#define MAX_INPUT   192
#define MAX_NEW_TOK 32
#define MAX_OUTPUT  1536

// 对话模板: system + user
static const char *TMPL_FMT =
    "<|im_start|>system\n%s<|im_end|>\n"
    "<|im_start|>user\n%s<|im_end|>\n"
    "<|im_start|>assistant\n";

// ---------------- 生成一份回复 ----------------
static void generate_reply(const char *user_text) {
    char prompt[MAX_INPUT + 256];
    snprintf(prompt, sizeof(prompt), TMPL_FMT, SYSTEM_PROMPT, user_text);

    int ids[512];
    int n_ids = mmt_encode(g_tok, prompt, ids, 512);
    if (n_ids <= 0) {
        dual_println("[E] encode failed");
        return;
    }
    if (n_ids > MM_MAX_CTX - MAX_NEW_TOK) {
        dual_printf("[W] prompt too long (%d)\n", n_ids);
        n_ids = MM_MAX_CTX - MAX_NEW_TOK;
    }
    dual_printf("[I] prompt tokens: %d\n", n_ids);

    // ---- prefill ----
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < n_ids; i++) {
        int64_t ti0 = esp_timer_get_time();
        int rc = mm_forward(&g_ctx, ids[i], i);
        if (rc != MM_OK) {
            dual_printf("[E] prefill failed at %d rc=%d\n", i, rc);
            return;
        }
        int64_t ti1 = esp_timer_get_time();
        // 进度: 原地刷新一行 (不刷屏)
        {
            long long el = (long long)((ti1 - t0) / 1000);
            char prog[80];
            snprintf(prog, sizeof(prog), "\r\x1b[K[prefill %d/%d] %lldms %.2ft/s",
                     i + 1, n_ids, el, el > 0 ? (i + 1) * 1000.0 / el : 0.0);
            out_str(prog);
        }
        (void)ti0;
        mm_dbg_io_reset();
        if ((i & 3) == 0) delay(1);   // 喂狗
    }
    int64_t t1 = esp_timer_get_time();
    float prefill_ms = (t1 - t0) / 1000.0f;
    out_str("\n");   // 进度行收尾换行
    dual_printf("[I] prefill %d tok in %.0f ms (%.2f tok/s)\n", n_ids, prefill_ms, n_ids * 1000.0f / prefill_ms);

    // ---- decode ----
    int pos = n_ids;
    uint32_t rng = (uint32_t)(esp_timer_get_time() ^ 0x5bd1e995u);
    if (rng == 0) rng = 0x1u;
    int token = (MM_TEMPERATURE > 0.0f)
              ? mm_sample(g_ctx.logits, MM_VOCAB, MM_TEMPERATURE, MM_TOPK, &rng)
              : mm_argmax(g_ctx.logits, MM_VOCAB);
    int eos = mmt_eos(g_tok);
    int64_t td0 = esp_timer_get_time();
    int generated = 0;

    out_str(">>> ");
    char out[600]; out[0] = 0;
    int  out_len = 0;
    // 回看窗口: 环形缓冲, 保存最近 MM_REPEAT_WINDOW 个 token
    static int hist[MM_REPEAT_WINDOW];
    int nhist = 0;
    for (int step = 0; step < MAX_NEW_TOK; step++) {
        if (token == eos) break;

        // ---- 重复检测 (n-gram) ----
        // 把当前 token 入窗后, 看末尾这段 n-gram 在窗口里出现过几次。
        // 只抓连续重复是不够的: 短语循环每个 token 都和上一个不同。
        hist[nhist % MM_REPEAT_WINDOW] = token; nhist++;
        {
            int win = nhist < MM_REPEAT_WINDOW ? nhist : MM_REPEAT_WINDOW;
            if (win >= MM_REPEAT_NGRAM) {
                int hits = 0;
                // 末尾 n-gram 的长度与起点(在窗口内的偏移);
                // 从最旧到最新扫, 比较每个 n-gram 是否与末尾相同
                for (int start = 0; start + MM_REPEAT_NGRAM <= win; start++) {
                    int same = 1;
                    for (int k = 0; k < MM_REPEAT_NGRAM; k++) {
                        int idx = (nhist - win + start + k) % MM_REPEAT_WINDOW;
                        int ref = (nhist - MM_REPEAT_NGRAM + k) % MM_REPEAT_WINDOW;
                        if (hist[idx] != hist[ref]) { same = 0; break; }
                    }
                    if (same) hits++;
                }
                // hits 至少含末尾自身那一次
                if (hits >= MM_REPEAT_MAXHIT) {
                    dual_printf("\n[W] repeat detected (%d-gram x%d), stop\n",
                                MM_REPEAT_NGRAM, hits);
                    break;
                }
            }
        }

        // 单行原地刷新: [进度] 已生成的文本
        char piece[8];
        int plen = mmt_decode_one(g_tok, token, piece, sizeof(piece) - 1);
        if (plen > 0) {
            piece[plen] = 0;
            // 累积到显示缓冲
            if (out_len + plen < (int)sizeof(out) - 1) {
                memcpy(out + out_len, piece, plen);
                out_len += plen;
                out[out_len] = 0;
            }
            // 这里不再整行重画 (会切断多字节); 只把完整新字符追加输出
            // 进度改用独立一行, 在生成结束后统一显示
            feed_bytes(piece, plen);
        }
        generated++;

        if (pos >= MM_MAX_CTX) break;
        int rc = mm_forward(&g_ctx, token, pos);
        if (rc != MM_OK) {
            dual_printf("\n[E] decode failed at pos %d rc=%d\n", pos, rc);
            break;
        }
        pos++;
        token = (MM_TEMPERATURE > 0.0f)
              ? mm_sample(g_ctx.logits, MM_VOCAB, MM_TEMPERATURE, MM_TOPK, &rng)
              : mm_argmax(g_ctx.logits, MM_VOCAB);
        delay(1);
    }
    int64_t td1 = esp_timer_get_time();
    float decode_ms = (td1 - td0) / 1000.0f;
    dual_println("\n<<<");
    dual_printf("[I] generated %d tok in %.0f ms (%.2f tok/s)\n", generated, decode_ms, generated > 0 ? generated * 1000.0f / decode_ms : 0.0f);
    dual_printf("[I] free PSRAM: %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

// ---------------- setup ----------------
void setup() {
    pinMode(BOOT_BTN_PIN, INPUT_PULLUP);   // BOOT 键
    Serial.begin(115200);    // USB CDC
    Uart0Serial.begin(115200, SERIAL_8N1, 44, 43);   // UART0: RX=44, TX=43
    delay(1500);             // 等 USB 枚举稳定

    // 启动横幅: 两个口各打一次 (让用户任意口都能看到)
    g_out_port = 0;
    Serial.println("=== MiniMind2-Small on ESP32-S3 [USB] ===");
    Serial.print("[fw] "); Serial.println(MM_FW_VERSION);
    Uart0Serial.println("=== MiniMind2-Small on ESP32-S3 [UART] ===");
    Uart0Serial.print("[fw] "); Uart0Serial.println(MM_FW_VERSION);
    g_out_port = 0;
    dual_println("");
    dual_println("=== MiniMind2-Small on ESP32-S3 ===");

    // 启动阶段: 强制双路输出 (g_out_port=-1 表示两个都打)
    g_out_port = -1;

    mmb_set_log_hook(log_to_serial);   // 关键: 否则日志走 UART0 看不到
    dual_println("[stage] mmb_init...");
    mmb_init();
    dual_println("[stage] mmb_init done");

    // 1. tokenizer
    dual_println("[stage] loading tokenizer...");
    g_tok = mmt_load("tokpack");
    if (!g_tok) {
        dual_println("[E] tokenizer load failed");
        return;
    }
    dual_println("[I] tokenizer loaded");

    // 2. 模型
    dual_println("[stage] enabling debug trace...");
    mm_set_debug(0);   // 关闭逐层打点 (已调通, 提速)
    dual_println("[stage] mm_model_init...");
    int rc = mm_model_init(&g_ctx, "weights", "scales");
    dual_printf("[stage] mm_model_init rc=%d\n", rc);
    if (rc != MM_OK) {
        dual_printf("[E] model init failed rc=%d\n", rc);
        dual_println("    请先烧权重");
        return;
    }
    dual_printf("[I] model ready: %d tensors\n", g_ctx.n_tensors);
    dual_printf("[I] free PSRAM: %u bytes\n",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    dual_println("");
    g_out_port = 0;   // 进入对话模式: 默认 USB, 收到输入后跟随来源
    dual_println("");
    dual_println("输入问题后回车, 输入 quit 退出:");
    // 提示符由 PC 端脚本显示, 固件不再输出
}

// ---------------- loop ----------------
// 从两个串口之一读一个字节; 都没数据返回 -1
static int read_any_serial(void) {
    if (Serial.available()) {
        g_out_port = 0;              // 输入来自 USB -> 回 USB
        return Serial.read();
    }
    if (Uart0Serial.available()) {
        g_out_port = 1;              // 输入来自 UART -> 回 UART
        return Uart0Serial.read();
    }
    return -1;
}

void loop() {
    static char line[MAX_INPUT];
    static int  len = 0;
    static uint32_t last_diag = 0;
    static int  last_btn = 1;
    static uint32_t btn_down_ms = 0;

    // BOOT 键: 下降沿 + 去抖 30ms 后触发
    int btn = digitalRead(BOOT_BTN_PIN);
    if (btn == 0 && last_btn == 1) {
        btn_down_ms = millis();
    } else if (btn == 0 && last_btn == 0 && btn_down_ms &&
               millis() - btn_down_ms > 30 && millis() - btn_down_ms < 200) {
        // 触发一次
        btn_down_ms = 0;
        if (g_tok && g_ctx.n_tensors > 0) {
            dual_println("");
            dual_println("=== [BOOT] 按键触发生成 ===");
            generate_reply("你好");
            dual_println("=== [BOOT] done ===");
            out_str("You> ");
        }
    }
    last_btn = btn;


    int ch;
    while ((ch = read_any_serial()) >= 0) {
        char c = (char)ch;

        // CR 或 LF 都当提交; \r\n 时忽略紧跟的 \n
        static int last_was_cr = 0;
        int is_enter = (c == '\r' || c == '\n');
        if (is_enter) {
            int skip = (c == '\n' && last_was_cr);
            last_was_cr = (c == '\r');
            if (skip) continue;
            line[len] = 0;
            dual_println("");
            if (len > 0) {
                if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) {
                    dual_println("bye");
                    while (true) delay(1000);
                }
                if (!g_tok || g_ctx.n_tensors == 0) {
                    Serial.println("[E] 模型未初始化, 检查权重分区");
                } else {
                    generate_reply(line);
                }
            }
            len = 0;
            dual_println("");
            out_str("You> ");
            continue;
        }

        if (len < MAX_INPUT - 1) {
            line[len++] = c;
            // 不回显 (PC 端已显示)
        }
    }
    delay(10);
}
