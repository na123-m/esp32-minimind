# GitHub 仓库设置清单

建仓后照着勾一遍，10 分钟搞定。

## 1. 新建仓库时填什么

| 字段 | 填法 |
|------|------|
| Repository name | `esp32-minimind` |
| Description | `MiniMind2-Small (26M) running on ESP32-S3 — pure C inference kernel, int4 quantized, no Python, fully offline` |
| Visibility | Public（要别人看得到就 public） |
| Initialize with README | **不勾**（本地已有） |
| Add .gitignore | **不选**（本地已有） |
| License | **不选**（本地已有 LICENSE） |

## 2. Topics（标签，影响被搜到）

建仓后在仓库页右上 ⚙️ 加：

```
esp32  esp32-s3  llm  minimind  edge-ai  embedded  tinyml
arduino  quantized  int4  on-device-ai  c
```

## 3. About 栏

- **Description**：同上面的英文描述
- **Website**：留空或填上游 `https://github.com/jingyaogong/minimind`
- ⚠️ **不要勾** "Use your GitHub Pages website"（没有页面）

## 4. 上传 Release（权重）

Releases → **Draft a new release**

| 字段 | 填法 |
|------|------|
| Tag | `v1.0.0` |
| Target | `main` |
| Title | `v1.0.0 — first ESP32-S3 port` |
| Description | 简述：MiniMind2-Small int4 权重 + tokenizer，配套烧录偏移量 |
| 附件 | 三个 `.bin` 文件 |

**Release 说明里必须写清楚烧录地址**，否则别人下下来不知道往哪烧：

```
weights  → 0x190000
scales   → 0xE10000
tokpack  → 0xEF0000
```

## 5. 分支保护（可选但推荐）

Settings → Branches → Add rule
- Branch name pattern: `main`
- ✅ Require a pull request before merging（一个人开发可以不开）

## 6. 与上游"挂钩"的三处动作

这是本次的核心，做完才叫"挂钩"：

### ① README 顶部写清衍生关系（已写）

见 `README.md` 的「与上游的关系」章节。

### ② 用 GitHub 的 Fork 关系（如果可能）

有两种做法：

- **做法 A（推荐）**：在 GitHub 上点上游仓库的 **Fork**，得到 `你的名字/minimind`，然后把本项目的文件推到这个 fork 的**新分支** `esp32-port`。
  - 好处：GitHub 会自动显示 "forked from jingyaogong/minimind"，天然挂钩
  - 坏处：仓库名会带 minimind，跟本项目不完全独立

- **做法 B（独立仓库，当前方案）**：新建 `esp32-minimind`，在 README 里明确声明。
  - 好处：定位清晰，专做 ESP32 移植
  - 需要手动维护"上游更新了怎么办"

### ③ 提 Issue / PR 告知上游（让作者知道）

在 jingyaogong/minimind 提个 **Issue**（不是 PR，避免给作者添维护负担）：

标题示例：
```
[Showcase] MiniMind2-Small running on ESP32-S3 (26M model, int4, pure C)
```

正文要点：
- 一句话说明做了什么（26M 模型跑在 ESP32-S3 上，纯 C，离线）
- 贴本项目链接
- 说明是**独立仓库**，不是要求合并
- 附一张串口输出截图（最有说服力）

作者如果感兴趣，可能会在 README 的「相关项目」里加你的链接——那是最高级别的"挂钩"。

## 7. 提交前检查清单

- [ ] `git status` 里**没有** `.bin` 文件（权重不该进 git）
- [ ] `LICENSE` 存在且是 Apache-2.0
- [ ] `NOTICE` 里写了修改说明
- [ ] `README.md` 里上游链接正确
- [ ] 没有把本地路径（`C:\Users\你的名字\...`）提交上去
- [ ] 没有 API key、token、密码

## 8. 别忘了一件事

`compile.bat` 里可能硬编码了作者本人的路径：

```cmd
set IDE=C:\Users\<你的用户名>\...
```

**这个必须改成占位符**，否则暴露个人信息。改成：

```cmd
set IDE=C:\path\to\arduino-ide
```

同理，`docs/ORIGINAL_BUILD_NOTES.md` 里的个人路径也要清理。
