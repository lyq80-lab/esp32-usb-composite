// OneNET 设备凭据模板
//
// 使用方式：
//   1. 复制本文件为同目录下的 onenet_secret.h
//        Copy-Item components/onenet_mqtt/include/onenet_secret.example.h `
//                  components/onenet_mqtt/include/onenet_secret.h
//   2. 填入自己的产品ID / 设备名 / 设备 token
//
// onenet_secret.h 已在 .gitignore 中，不会上传到仓库。
#pragma once

#define ONENET_PID    "你的产品ID"        // 控制台 → 产品概况
#define ONENET_DEV    "你的设备名称"      // 控制台 → 设备详情
#define ONENET_TOKEN  "你的设备token"     // 整串鉴权信息，可用 web/tools/token.js 生成
