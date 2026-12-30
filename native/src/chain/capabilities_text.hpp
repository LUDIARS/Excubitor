// Domain: service-chain
// The words of spec/interface/capabilities.json. service_node_test fails when the two are not the same.
#pragma once

namespace excubitor::chain {

inline constexpr const char* kCapabilitiesText = R"json({
  "schema": "1.0.0",
  "service": "excubitor",
  "revision": 1,
  "summary": "サービスを起動、停止、再起動する",
  "answers": [
    {
      "subject": "service.restart",
      "version": "1.0.0",
      "summary": "サービスを動かし直し、死活確認が通るまで見届ける",
      "needs": {"build": {"type": "enum", "required": false, "values": ["auto", "never"]}, "code": {"type": "id", "required": true}},
      "outcomes": [
        {
          "name": "restarted",
          "gives": {
            "changed": {"type": "bool", "required": true},
            "code": {"type": "id", "required": true},
            "git-hash": {"type": "id", "required": false},
            "health": {"type": "enum", "required": true, "values": ["alive", "ok"]},
            "pid": {"type": "positive", "required": false},
            "running": {"type": "bool", "required": true}
          },
          "touches": []
        }
      ],
      "errors": [
        {"name": "build-failed", "retryable": false, "effect": "partial", "recovery": "correct"},
        {"name": "build-timeout", "retryable": false, "effect": "partial", "recovery": "manual"},
        {"name": "catalog-changed", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "daily-update-active", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "env-missing", "retryable": false, "effect": "none", "recovery": "correct"},
        {"name": "exited", "retryable": false, "effect": "committed", "recovery": "manual"},
        {"name": "launch-credential", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "port-in-use", "retryable": false, "effect": "none", "recovery": "correct"},
        {"name": "service-busy", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "spawn-failed", "retryable": false, "effect": "unknown", "recovery": "reconcile"},
        {"name": "stop-failed", "retryable": false, "effect": "unknown", "recovery": "reconcile"},
        {"name": "supervisor-failed", "retryable": false, "effect": "unknown", "recovery": "reconcile"},
        {"name": "supervisor-outdated", "retryable": false, "effect": "none", "recovery": "manual"},
        {"name": "supervisor-unavailable", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "unhealthy", "retryable": false, "effect": "committed", "recovery": "manual"},
        {"name": "vault-unavailable", "retryable": true, "effect": "none", "recovery": "retry"}
      ],
      "events": [],
      "exec": {
        "mode": "job",
        "effect": "write",
        "dedupe": "durable",
        "cancel": "none",
        "waitMs": 1000,
        "timeoutMs": 2400000,
        "heartbeatMs": 1860000,
        "retainMs": 3600000,
        "maxAttempts": 1,
        "via": "relay",
        "report": "self"
      },
      "auth": {"actor": "service", "scopes": ["service.control"], "resource": ["code"], "approval": "none"},
      "lifecycle": {"state": "active"}
    },
    {
      "subject": "service.start",
      "version": "1.0.0",
      "summary": "サービスを起動し、死活確認が通るまで見届ける",
      "needs": {"build": {"type": "enum", "required": false, "values": ["auto", "never"]}, "code": {"type": "id", "required": true}},
      "outcomes": [
        {
          "name": "started",
          "gives": {
            "changed": {"type": "bool", "required": true},
            "code": {"type": "id", "required": true},
            "git-hash": {"type": "id", "required": false},
            "health": {"type": "enum", "required": true, "values": ["alive", "ok"]},
            "pid": {"type": "positive", "required": false},
            "running": {"type": "bool", "required": true}
          },
          "touches": []
        },
        {
          "name": "unchanged",
          "gives": {
            "changed": {"type": "bool", "required": true},
            "code": {"type": "id", "required": true},
            "git-hash": {"type": "id", "required": false},
            "health": {"type": "enum", "required": true, "values": ["alive", "ok"]},
            "pid": {"type": "positive", "required": false},
            "running": {"type": "bool", "required": true}
          },
          "touches": []
        }
      ],
      "errors": [
        {"name": "build-failed", "retryable": false, "effect": "partial", "recovery": "correct"},
        {"name": "build-timeout", "retryable": false, "effect": "partial", "recovery": "manual"},
        {"name": "catalog-changed", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "daily-update-active", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "env-missing", "retryable": false, "effect": "none", "recovery": "correct"},
        {"name": "exited", "retryable": false, "effect": "committed", "recovery": "manual"},
        {"name": "launch-credential", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "port-in-use", "retryable": false, "effect": "none", "recovery": "correct"},
        {"name": "service-busy", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "spawn-failed", "retryable": false, "effect": "unknown", "recovery": "reconcile"},
        {"name": "supervisor-failed", "retryable": false, "effect": "unknown", "recovery": "reconcile"},
        {"name": "supervisor-outdated", "retryable": false, "effect": "none", "recovery": "manual"},
        {"name": "supervisor-unavailable", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "unhealthy", "retryable": false, "effect": "committed", "recovery": "manual"},
        {"name": "vault-unavailable", "retryable": true, "effect": "none", "recovery": "retry"}
      ],
      "events": [],
      "exec": {
        "mode": "job",
        "effect": "write",
        "dedupe": "durable",
        "cancel": "none",
        "waitMs": 1000,
        "timeoutMs": 2400000,
        "heartbeatMs": 1860000,
        "retainMs": 3600000,
        "maxAttempts": 1,
        "via": "relay",
        "report": "self"
      },
      "auth": {"actor": "service", "scopes": ["service.control"], "resource": ["code"], "approval": "none"},
      "lifecycle": {"state": "active"}
    },
    {
      "subject": "service.stop",
      "version": "1.0.0",
      "summary": "サービスを止める",
      "needs": {"code": {"type": "id", "required": true}},
      "outcomes": [
        {
          "name": "stopped",
          "gives": {"changed": {"type": "bool", "required": true}, "code": {"type": "id", "required": true}, "running": {"type": "bool", "required": true}},
          "touches": []
        },
        {
          "name": "unchanged",
          "gives": {"changed": {"type": "bool", "required": true}, "code": {"type": "id", "required": true}, "running": {"type": "bool", "required": true}},
          "touches": []
        }
      ],
      "errors": [
        {"name": "catalog-changed", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "daily-update-active", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "service-busy", "retryable": true, "effect": "none", "recovery": "retry"},
        {"name": "stop-failed", "retryable": false, "effect": "unknown", "recovery": "reconcile"},
        {"name": "supervisor-failed", "retryable": false, "effect": "unknown", "recovery": "reconcile"},
        {"name": "supervisor-outdated", "retryable": false, "effect": "none", "recovery": "manual"},
        {"name": "supervisor-unavailable", "retryable": true, "effect": "none", "recovery": "retry"}
      ],
      "events": [],
      "exec": {
        "mode": "job",
        "effect": "write",
        "dedupe": "durable",
        "cancel": "none",
        "waitMs": 1000,
        "timeoutMs": 90000,
        "heartbeatMs": 70000,
        "retainMs": 3600000,
        "maxAttempts": 1,
        "via": "relay",
        "report": "self"
      },
      "auth": {"actor": "service", "scopes": ["service.control"], "resource": ["code"], "approval": "none"},
      "lifecycle": {"state": "active"}
    }
  ],
  "asks": [],
  "tells": [],
  "hears": [],
  "machines": []
})json";

} // namespace excubitor::chain
