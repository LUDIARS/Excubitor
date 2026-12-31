// Domain: http-api
// Public discovery contract from src/hub/router.ts. Action descriptors are data only.
#pragma once
#include <lapilli/json.hpp>

namespace excubitor::backend {
inline std::string corpus_manifest(const std::string& version) {
    auto manifest = lapilli::json::parse(R"hub({
  "service": "excubitor",
  "displayName": "Excubitor (運用コア)",
  "version": "",
  "corpusApi": 1,
  "health": "/api/hub/health",
  "data": [
    {
      "id": "summary",
      "path": "/api/hub/summary",
      "scope": "multi",
      "title": "運用サマリ"
    },
    {
      "id": "services",
      "path": "/api/hub/services",
      "scope": "multi",
      "title": "サービス一覧"
    },
    {
      "id": "apps",
      "path": "/api/hub/apps",
      "scope": "multi",
      "title": "ローカルアプリ"
    },
    {
      "id": "errors",
      "path": "/api/hub/errors",
      "scope": "multi",
      "title": "エラータスク"
    },
    {
      "id": "app-control",
      "path": "/api/v1/services/:code/control",
      "scope": "multi",
      "title": "アプリ操作"
    }
  ],
  "actions": [
    {
      "id": "app-launch",
      "title": "起動",
      "method": "POST",
      "path": "/api/v1/services/:code/control",
      "body": {
        "action": "start"
      },
      "appliesTo": "apps"
    },
    {
      "id": "app-stop",
      "title": "停止",
      "method": "POST",
      "path": "/api/v1/services/:code/control",
      "body": {
        "action": "stop"
      },
      "appliesTo": "apps"
    }
  ],
  "panels": [
    {
      "id": "local-apps",
      "kind": "declarative",
      "title": "ローカルアプリ",
      "icon": "🖥",
      "ui": {
        "descriptorVersion": 1,
        "title": "ローカルアプリ",
        "sections": [
          {
            "components": [
              {
                "type": "list",
                "dataSource": "apps",
                "itemsPath": "apps",
                "itemKey": "code",
                "empty": "ローカルアプリが登録されていません",
                "item": {
                  "title": "{name}",
                  "subtitle": "{app_kind}",
                  "meta": "状態: {state}",
                  "actions": [
                    {
                      "label": "起動",
                      "dataId": "app-control",
                      "method": "POST",
                      "params": {
                        "code": "{code}"
                      },
                      "body": {
                        "action": "start"
                      },
                      "success": "起動しました"
                    },
                    {
                      "label": "停止",
                      "dataId": "app-control",
                      "method": "POST",
                      "params": {
                        "code": "{code}"
                      },
                      "body": {
                        "action": "stop"
                      },
                      "success": "停止しました",
                      "confirm": "停止しますか？"
                    }
                  ]
                }
              }
            ]
          }
        ]
      }
    }
  ],
  "auth": "none"
})hub");
    manifest["version"] = version;
    return lapilli::json::stringify(manifest);
}
}
