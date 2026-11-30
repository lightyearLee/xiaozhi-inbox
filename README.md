# 小智桌面消息

写入位置为 `main` 分支的 [xiaozhi/message.json](xiaozhi/message.json)。这是公开订阅源，提交内容和历史均可被读取。

- [JSON Schema](message.schema.json) 定义字段与长度。
- [三条消息示例](examples/messages.json) 展示多设备合并写入后的格式。单条消息也放在同一个数组中，空数组表示当前无消息。
- [匿名读取原文](https://raw.githubusercontent.com/lightyearLee/xiaozhi-inbox/main/xiaozhi/message.json)。设备预览每两分钟读取一次，待机时依次显示。

## 写入约定

使用 UTF-8 JSON，顶层 `version` 为 1。按写入顺序把新事件追加到 `messages` 末尾，最多保留最近 20 条。每条必须带稳定且全局唯一的 `id` 和正文 `text`，可用 `title` 标明来源。重试同一事件时沿用原 ID；需要再次提醒时生成新 ID。正文最多 160 个 Unicode 码点，标题最多 20 个。设备离线期间若消息已经被移出文件，恢复联网后可能收不到该条。

通过 GitHub Contents API 更新时，先 GET 文件，取得其当前 blob SHA 和内容；若已有本次 ID 则完成，否则追加、裁剪至最近 20 条、校验后将新 JSON 编成 UTF-8 Base64，并带原 SHA 和 `branch: main` 执行 PUT。遇到并发冲突时重新 GET、合并、重试。发送程序使用仅对本仓库有 Contents 写权限的凭据。读取公开文件无需密钥。

[GitHub 文件 API 文档](https://docs.github.com/en/rest/repos/contents#create-or-update-file-contents)
