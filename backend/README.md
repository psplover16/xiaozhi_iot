# xiaozhi_iot 後端 MVP（G-06B）

FastAPI + SQLite 最小後端：接收感測批次、驗 Token、入庫、回 ACK。
協定契約由裝置端 G-06A 定案（`components/net_manager/include/cloud_proto_core.h`），
本後端嚴格照該契約實作；語音 AI 與儀表板不在 MVP 範圍。

## 端點

| 端點 | 說明 |
|---|---|
| `POST /v1/records/batch` | JSON v1 感測批次（每批 ≤50 筆），回 `accepted_from`／`accepted_to`／`accepted_count` |
| `GET /v1/health` | Web「測試連線」探測，回 `{"schema_version":1,"ok":true}` |
| `POST /v1/voice/chat` | Stub：驗 Token 後明確回 `501 not_implemented`，不假裝成功 |

所有請求須帶 `Authorization: Bearer <token>` 與
`X-Device-Id: xiaozhi-<12 位小寫 hex eFuse MAC>`。

行為要點：

- 以 `(device_id, seq_epoch, seq_id)` 為主鍵去重；ACK 遺失重傳同一批
  回相同 ACK、不產生重複紀錄。
- Token 錯誤（401）、格式／範圍錯誤（422）、`record_count` 與
  seq 範圍不一致：一律不入庫，裝置保留離線資料。
- 資料庫中途寫入失敗時只 ACK 已入庫的連續前綴（partial ACK）；
  一筆都寫不進去回 500、不給 ACK。
- seq 跨 65535 由裝置依 `seq_epoch` 切批，後端以 epoch 區分同 seq_id。

## 啟動

```bash
cd backend
python3 -m venv .venv && . .venv/bin/activate
pip install -r requirements.txt
export XIAOZHI_CLOUD_TOKEN='<32~64 字元隨機 Token，與裝置 Web 設定相同>'
uvicorn app:app --host 0.0.0.0 --port 8000
```

環境變數：

- `XIAOZHI_CLOUD_TOKEN`：明文 Token（只在啟動時雜湊，程式內只保留
  SHA-256 雜湊，不寫入 DB、不進 log）。或改用
  `XIAOZHI_CLOUD_TOKEN_SHA256` 直接提供雜湊，兩者擇一。
  未設定時端點回 503，裝置保留資料、不刪除。
- `XIAOZHI_DB_PATH`：SQLite 檔案路徑，預設 `backend/data/xiaozhi.db`。

## 與裝置對接

裝置 Web 設定頁把 `server_url`（API Base URL）設為本後端位址，
例如 `http://192.168.1.10:8000`（結尾斜線可有可無，裝置會正規化），
`cloud_token` 填與 `XIAOZHI_CLOUD_TOKEN` 相同的值，再按「測試連線」
確認 `/v1/health` 通。正式環境請走 HTTPS（見下方部署選項），
Token 不要用在公開網路的明文 HTTP 上。

## 測試

```bash
pip install -r requirements-dev.txt
python -m pytest tests/ -q
```

涵蓋：完整 ACK、重傳去重、Token 錯誤不入庫、格式錯誤不入庫、
seq 跨 65535（epoch 切批）、partial ACK、voice stub 501。

## 部署選項（待 Lin 決定，本文件不替你選）

1. **家用主機／樹莓派直接跑 uvicorn**：最簡單，區網內 HTTP 即可；
   對外需自行處理 DDNS、防火牆與 HTTPS。
2. **反向代理（Caddy／nginx）+ HTTPS**：Caddy 可自動申請憑證，
   適合有網域、要從外網連回家的情況；uvicorn 只聽 localhost。
3. **雲端 VPS／容器平台**：裝置從任何網路都能連；需評估月費、
   資料放在雲端的隱私與備份。SQLite 單檔備份簡單（複製檔案），
   多使用者／高並發時再評估 PostgreSQL（tasks.md 已載明）。

無論哪種，Token 都只經環境變數注入，不要寫進程式碼或 git。
