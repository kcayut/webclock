#pragma once
#if __has_include("esphome/components/rlcd_muse/muse_transport.h")
#include "esphome/components/rlcd_muse/muse_transport.h"
#else
#include "../components/rlcd_muse/muse_transport.h"
#endif

namespace rlcd_muse {

// Only stable, non-sensitive categories leave the transport.
struct Diagnostic {
  const char *event, *en, *zh, *ja;
};

inline Diagnostic diagnostic(muse_lookup_t issue) {
  switch (issue) {
    case MUSE_LOOKUP_REVOKED: return {"Refresh HTTP 401", "Check Muse sign-in", "請確認 Muse 登入狀態", "Muse のログインを確認"};
    case MUSE_LOOKUP_DENIED: return {"Refresh HTTP 403", "Access denied", "Muse 拒絕存取", "アクセス拒否"};
    case MUSE_LOOKUP_AUTH: return {"Access rejected", "Check Muse account", "請確認 Muse 帳號", "Muse のアカウント確認"};
    case MUSE_LOOKUP_MEMORY: return {"Memory low", "Low memory", "記憶體不足", "メモリ不足"};
    case MUSE_LOOKUP_CREDENTIALS: return {"Pairing read failed", "Pairing read failed", "配對資料讀取失敗", "登録の読取失敗"};
    case MUSE_LOOKUP_SAVE: return {"Refresh save failed", "Could not save sign-in", "授權儲存失敗", "認証の保存失敗"};
    case MUSE_LOOKUP_REFRESH: return {"Refresh failed", "Sign-in refresh failed", "授權更新失敗", "認証の更新失敗"};
    case MUSE_LOOKUP_EMPTY: return {"No Muse VM", "No Muse assistant", "找不到 Muse 助理", "Muse 未設定"};
    case MUSE_LOOKUP_TARGET: return {"VM not configured", "Set up Muse assistant", "請設定 Muse 助理", "Muse の設定を確認"};
    case MUSE_LOOKUP_API: return {"VM lookup failed", "Assistant lookup failed", "助理查詢失敗", "アシスタント取得失敗"};
    case MUSE_CHAT_PAIR: return {"Pairing required", "Check pairing", "請確認配對", "登録を確認"};
    case MUSE_CHAT_LOCKED: return {"VM locked", "Unlock Muse in app", "請在手機解鎖 Muse", "Muse ロック中"};
    case MUSE_CHAT_DEVICE: return {"Device rejected", "Check device access", "請確認裝置授權", "端末の認証を確認"};
    case MUSE_CHAT_CLOCK: return {"Time check failed", "Check clock time", "請確認桌鐘時間", "時計の時刻を確認"};
    case MUSE_CHAT_TLS: return {"Chat TLS failed", "TLS connection failed", "TLS 連線失敗", "TLS 接続失敗"};
    case MUSE_CHAT_HTTP: return {"Service HTTP error", "Muse service error", "Muse 服務錯誤", "Muse サービスエラー"};
    case MUSE_CHAT_TIMEOUT: return {"Chat timeout", "Connection timed out", "連線逾時", "接続タイムアウト"};
    case MUSE_CHAT_SESSION: return {"Session setup failed", "Session setup failed", "建立連線失敗", "接続開始に失敗"};
    case MUSE_CHAT_SOCKET: return {"Socket error", "Connection lost", "連線中斷", "接続が切れました"};
    case MUSE_CHAT_SUBSCRIBE: return {"Subscription failed", "Reply link failed", "回覆連線失敗", "応答の接続失敗"};
    case MUSE_TURN_START: return {"Text start failed", "Recording failed", "無法開始錄音", "録音開始に失敗"};
    case MUSE_TURN_AUDIO: return {"Text audio lost", "Recording interrupted", "錄音中斷", "録音が中断されました"};
    case MUSE_TURN_TIMEOUT: return {"Text reply timeout", "Reply timed out", "等待回覆逾時", "応答タイムアウト"};
    case MUSE_TURN_FAILED: return {"Text reply failed", "No Muse reply", "桌鐘未收到回覆", "応答が届きません"};
    default: return {"Muse unavailable", "Muse unavailable", "Muse 連線失敗", "Muse 接続失敗"};
  }
}

inline Diagnostic call_diagnostic(muse_call_t state) {
  switch (state) {
    case MUSE_CALL_NO_PHONE: return {"Call BLE offline", "Phone disconnected", "手機藍牙未連線", "スマホ未接続"};
    case MUSE_CALL_NO_CLIENT: return {"Call client missing", "Voice not ready", "手機語音尚未就緒", "通話準備中"};
    case MUSE_CALL_TIMEOUT: return {"Call timeout", "Voice timed out", "即時語音連線逾時", "通話タイムアウト"};
    case MUSE_CALL_SETUP: return {"Call setup needed", "Set up calls in Muse", "請在手機設定語音", "Muse で通話を設定"};
    case MUSE_CALL_FAILED: return {"Call failed", "Live voice unavailable", "無法開始即時語音", "音声通話を開始できません"};
    default: return {};
  }
}

}  // namespace rlcd_muse
