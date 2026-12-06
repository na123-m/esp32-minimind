# 仓库配置与上游关联

## 建仓

仓库名 `esp32-minimind`，不勾选 README / .gitignore / LICENSE，本地已有。

```bash
git remote add origin git@github.com:na123-m/esp32-minimind.git
git push -u origin main
```

**提交身份**（`.git/config` 中已设定，此处备查以便换机重配）。若不设置，GitHub 上的 commit 不会链接到你的主页：

```bash
git config user.name  "你的用户名"
git config user.email "你的邮箱"
```

想避免暴露真实邮箱，可在 GitHub `Settings → Emails` 勾选 **Keep my email addresses private**，
然后使用页面给出的 `ID+username@users.noreply.github.com` 作为提交邮箱。
该地址同样能把 commit 归属到账号，且不会在公开仓库中留下真实邮箱。

### 推送方式

HTTPS 与 SSH 两种均可，按网络环境选择：

```bash
# HTTPS（需要 personal access token 作为密码）
git remote add origin https://github.com/<用户名>/esp32-minimind.git

# SSH（需要先把公钥加到 GitHub → Settings → SSH and GPG keys）
git remote add origin git@github.com:<用户名>/esp32-minimind.git
```

若 HTTPS 推送出现 TLS 握手失败（`GnuTLS recv error`、连接被重置等），
通常是所在网络对 `github.com:443` 的限制所致，可改用 SSH（22 端口），
或配置代理。用 `ssh -T git@github.com` 可快速验证 SSH 是否已认证成功：

```
Hi <用户名>! You've successfully authenticated, but GitHub does not provide shell access.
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

本项目为独立仓库，通过以下四处声明与上游建立关联。

### 1. 许可证继承

保留上游 Apache-2.0 的 `LICENSE` 文件，`NOTICE` 中按「代码 / 权重」两层说明来源与新增内容。

### 2. README 声明

README「许可」一节用表格区分代码与权重的不同来源，并声明模型结构未被修改。

### 3. 上游版本锚定

README 与 `NOTICE` 中同时给出上游仓库与**具体模型页面**（MiniMind2-Small）。上游主线已更新至 minimind-3，仅写仓库链接会让读者看到不同代际的代码，务必锚定到 MiniMind2-Small。

### 4. 上游仓库 Issue

在 `jingyaogong/minimind` 提交 Issue 告知存在该移植，不提交 PR。

标题：

```
[Showcase] MiniMind2-Small running on ESP32-S3 (26M, int4, pure C)
```

内容包含：实现概述、仓库链接、明确说明为独立仓库不请求合并、启动输出截图。

## 提交前检查

**发布阻塞项（缺一不可）：**

- [ ] `NOTICE` 中的 `<YOUR NAME>` 已替换为真实作者名或 GitHub 用户名
- [ ] `GITHUB_SETUP.md` 中的 `<用户名>` 已替换
- [ ] `.git/config` 的 `user.name` / `user.email` 已改为你的 GitHub 身份
- [ ] `.bin` 文件未被 git 跟踪

**正确性检查：**

- [ ] `LICENSE` 为 Apache-2.0 全文
- [ ] `NOTICE` 包含代码/权重两层声明与修改说明
- [ ] README 中不存在未实现功能的描述性陈述

**安全清理：**

- [ ] 代码与文档中无本地绝对路径、用户名、凭证

检查命令：

```bash
# 占位符是否残留（应为空）
git grep -nE '<YOUR NAME>|<用户名>'

# 权重是否误入版本库（应为空）
git ls-files | grep '\.bin$'

# 敏感信息（应为空）
git grep -nE 'C:\\\\Users|sk-|ghp_|password|noreply@example\.com'
```
