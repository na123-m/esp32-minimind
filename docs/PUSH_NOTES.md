# 推送环境备忘

记录本机向 GitHub 推送时遇到的环境限制与对应做法。**这些是本机/网络的限制，不是仓库问题**，换台机器可能完全不适用。

## 网络

| 目标 | 端口 | 状态 |
|------|------|------|
| `api.github.com` | 443 | ✅ 可用 |
| `github.com` | 443 | ❌ TLS 握手被中断（`GnuTLS recv error -110`），HTTPS 推送不可用 |
| `github.com` | 22 | ✅ 可用，SSH 推送可行 |

**结论：必须走 SSH，不能用 HTTPS。**

## 认证

- SSH 密钥：`~/.ssh/id_ed25519_github`，`~/.ssh/config` 已配置 `Host github.com` 指向该密钥
- 首次使用需将公钥加到 GitHub：Settings → SSH and GPG keys

## Token 权限现状（fine-grained）

实测于本机：

| 操作 | 结果 |
|------|------|
| 建仓库 `POST /user/repos` | ✅ |
| 提 Issue `POST /issues` | ✅ |
| 写文件 `POST /git/blobs` | ❌ 403 |
| 建 Release | ❌ 403 |
| 删仓库 `DELETE /repos/...` | ❌ 403 |

**缺的是 `Contents: Read and write`。** 补齐后上述写操作即可用。

## 遗留待办

- [ ] 删除探测时建出的私有空仓库 `na123-m/__perm_probe_delete_me`
