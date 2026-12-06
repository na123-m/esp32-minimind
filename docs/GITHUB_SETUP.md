# 仓库配置与上游关联

## 建仓

仓库名 `esp32-minimind`，不勾选 README / .gitignore / LICENSE，本地已有。

```bash
git remote add origin git@github.com:<用户名>/esp32-minimind.git
git push -u origin main
```

## 仓库元信息

Description：

```
MiniMind2-Small (26M) on ESP32-S3. Pure C inference, int4 quantized, offline.
```

Topics：

```
esp32 esp32-s3 llm minimind edge-ai embedded tinyml arduino int4
```

## Release 发布

Releases → Draft a new release

- Tag：`v1.0.0`
- Target：`main`
- 附件：三个 `.bin` 文件
- 说明：复制 `docs/RELEASE_NOTES_v1.0.0.md`

## 与上游的关联方式

本项目为独立仓库，通过以下三处声明与上游建立关联。

### 1. 许可证继承

保留上游 Apache-2.0 的 `LICENSE` 文件，`NOTICE` 中列出本项目新增内容。

### 2. README 声明

README 末节注明模型与训练方法来源，并链接上游仓库。

### 3. 上游仓库 Issue

在 `jingyaogong/minimind` 提交 Issue 告知存在该移植，不提交 PR。

标题：

```
[Showcase] MiniMind2-Small running on ESP32-S3 (26M, int4, pure C)
```

内容包含：实现概述、仓库链接、明确说明为独立仓库不请求合并、启动输出截图。

## 提交前检查

- `.bin` 文件未被 git 跟踪
- `LICENSE` 为 Apache-2.0
- `NOTICE` 包含修改声明
- 代码与文档中无本地绝对路径、用户名、凭证

检查命令：

```bash
git ls-files | grep '\.bin$'
git grep -nE 'C:\\\\Users|sk-|ghp_|password'
```
