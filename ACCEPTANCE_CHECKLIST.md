# T-06-05 硬體驗收清單（待 Lin 上機執行）

> 狀態：**尚未執行**。本清單是操作與判讀依據，不是通過紀錄。
> 已完成的可執行部分：Unity 整合案例（`test_phase6_acceptance.c`、
> `test_phase6_stress.c`，編入韌體未上機）、host 長效模擬
> （`host_tests/run_stress.sh`，純邏輯）、下方靜態記憶體預算核對。
> 三項硬體驗收全部實際執行並記錄後，T-06-05 才可勾選。

## 0. 前置

- [x] 目標晶片與 sdkconfig 已修正（2026-12-12）：`sdkconfig.defaults`
      鎖定 `CONFIG_IDF_TARGET="esp32s3"`、16MB Flash、
      `CONFIG_SPIRAM_MODE_OCT=y` 80 MHz；`idf.py set-target esp32s3`
      全量重建 exit 0、0 warning，bin 0x20B010（app 分區 49% free）。
      上機仍須確認開機 log 的 PSRAM 容量/模式與板子一致。
- [ ] `idf.py -p <PORT> flash monitor`，保存完整 serial log 到檔案
      （判讀靠下方關鍵字，事後可 grep）。
- [ ] 開機 log 應出現依序：`=== Xiaozhi IoT Booting Up ===`、
      `PSRAM: <N> MB (Octal)`、`scan: valid=... unsynced=...`、
      `seq continuation: epoch=... next=...`、
      `Boot memory: SRAM free ... (min ...) PSRAM free ... (min ...)`、
      `=== Startup Complete (Core0: sensor/net/sync | Core1: audio/OLED) ===`
      （實際字串以 log 為準）。
- [ ] 先跑 Unity：開機按住 GPIO 1 >300 ms 進選單
      （log `Boot hold >300ms: entering Unity Test Menu`），
      執行全部案例，記錄通過/失敗數；`[phase6]` 四個案例
      （seq 200k、torn-tail ×5、drain 5000、heap snapshot）與
      pre-roll 2h 案例必須在列且通過，heap 案例會印
      `T-06-05 heap: SRAM free=... min=...`。

## 1. 拔插電源 ×5（斷電不遺失）

前提：裝置已正常運行 ≥5 分鐘（EEPROM/SD 已有歸檔紀錄），
雲端可連或不可連皆可，但五次條件一致並記錄。

每一次（i = 1..5）：
- [ ] 記錄拔電前 OLED 時間與 Dashboard `sync_pending`（若可連）。
- [ ] 運行中直接拔 USB（不要先關機），等 ≥10 秒，重新上電。
- [ ] 判讀 log：
  - `scan: valid=<n> unsynced=<n> corrupt=<n> write_idx=<n>`：
    valid 不應比拔電前減少超過 1（最多損失正在寫的那一筆）；
    corrupt 增量 ≤1（撕裂尾端），且若出現
    `Torn-write slot <n> marked for repair overwrite` 屬預期修復。
  - `seq continuation: epoch=<e> next=<s> ... skipped_crc=<n>`：
    next 必須大於所有既有紀錄（不得重用 seq、不得歸零，
    除非 epoch 同時 +1）。
  - 無 `Guru Meditation`、無 watchdog reset、無 boot loop；
    `=== Startup Complete` 正常出現。
  - OLED 時鐘在上電後 ≤1 分鐘內顯示正確時間（DS3231 走時；
    若已連網，`取得 IP，啟動 SNTP 校時` 後校正）。
- [ ] 五次全部符合才算本項通過；任一次 valid 大幅減少、
      seq 重用、或需手動修復才開機，即記錄 log 並回報，不要勾選。

## 2. 無 SD 卡對話（TTS 不依賴 SD）

- [ ] 關機拔除 SD 卡，開機。log 應出現
      `SD not mounted: degraded storage mode`，且系統仍完成啟動
      （感測、OLED、Wi-Fi 正常，EEPROM 歸檔繼續）。
- [ ] 喚醒並提問一題需要雲端回覆的問題（需後端 `/v1/voice/chat`
      已部署；未部署時本項只能驗證到「明確錯誤、不當機、
      不假裝成功」，記錄為待後端，不得宣稱對話通過）。
- [ ] 判讀：喇叭完整播出回覆；log 有 `TTS finished`（app_voice）
      與 `tts finished: 0`；無 `/sdcard/cache` 相關錯誤、
      無因無 SD 而回錯誤的路徑。
- [ ] 播放中短按按鍵打斷（barge-in）：聲音應立即停止
      （主觀 <50 ms 量級），之後可再次喚醒。
- [ ] 重新插回 SD（建議關機插），開機後 log 無 SD 錯誤，
      離線期間 EEPROM 紀錄開始補傳（見第 4 節關鍵字）。

## 3. 長效運行 2 小時（SGP41 1s / OLED / Wi-Fi 並存）

- [ ] 正常配網、雲端開啟、SD 已插入，連續運行 ≥2 小時，
      期間至少喚醒對話 3 次、開 Web Dashboard 2 次。
- [ ] 開始與結束各記錄一次 `Boot memory` 類數值：結束時重開機
      看 `Boot memory: SRAM free <a> KB (min <b> KB)` 的 **min**
      是上次運行期間的最低水位嗎？注意：min 是本次開機後至今的
      最低值，重開機會重置；要量 2 小時水位，請在運行中透過
      Unity heap 案例或 Dashboard 觀察，或結束前不要重開機，
      改看運行中 log/狀態。判讀標準：**SRAM min > 2 KB**。
- [ ] PSRAM 無洩漏判讀：PSRAM free 在對話前後應回到相近水位
      （TTS 256 KB 緩衝釋放後回收）；2 小時後 free 不應單調
      下降超過約 64 KB（容忍碎片）。若單調下降，記錄曲線回報。
- [ ] SGP41：Dashboard VOC/NOx 每秒更新（1 s 採樣），
      warmup 後不再顯示 null；OLED 時鐘秒針連續跳動無凍結
      （10 FPS 渲染主觀判讀），底部雙頁每 4 秒輪播。
- [ ] 無 watchdog、無重啟（log 無第二次 `Booting Up`）、
      EEPROM 未同步數在連網時能排空到 0 附近
      （`backlog drained, live upload unlocked` 出現）。
- [ ] 結束後記錄：運行時間、SRAM min、PSRAM free 起訖、
      是否重啟、異常 log 摘錄。

## 4. 補傳/雲端判讀關鍵字（附帶觀察）

- 正常：`[sd_offline_dir] ACKed <a>/<b> records`、`[eeprom_blackbox] ACKed ...`
  （來源名以註冊為準）、`backlog drained, live upload unlocked`。
- 保留不刪（預期行為，非故障）：`no valid ACK (...), retaining
  <n> records` —— 斷網/Token 錯/後端未部署時應出現且資料保留；
  連網恢復後應自行續傳，不需重開機。
- 後端去重：ACK 遺失重傳後，後端同一
  `(device_id, seq_epoch, seq_id)` 不得出現兩筆
  （查 backend SQLite 驗證，見 `backend/README.md`）。

## 5. 靜態記憶體預算（build 實測，非上機量測）

`idf.py size`（ESP-IDF v6.1.1，esp32s3 目標，2026-12-12 重建）：

| 項目 | Used | Remain | Total |
|---|---|---|---|
| DIRAM（.text+.data+.bss） | 201,026 B | 140,734 B | 341,760 B |
| IRAM（vectors+.text） | 16,384 B | 0 B（S3 固定區段） | 16,384 B |
| Flash code+data | 1,981,850 B | app 分區 49% free | bin 0x20B010 |

- 收尾前 DRAM remain 僅 6,789 B：主因是 Unity EEPROM mock
  32 KB × 3 份 static BSS（每 test TU 一份）。已改為 PSRAM
  動態配置；esp32s3 目標 DIRAM remain 140,734 B，SRAM min >2 KB
  才有現實餘裕。**不要**把 mock 改回 static。
- DIRAM remain 140,734 B：新增 IRAM 函式/中斷處理前先看 size。
- PSRAM 固定/上限配置（程式碼盤點）：感測快取 512 KB、
  音訊錄製緩衝 320 KB、TTS 緩衝 ≤256 KB（+播放副本 ≤256 KB
  暫態）、錄音 ring 64 KB、SR PCM ring 32 KB、EEPROM 轉存
  暫態 ≤32 KB、pre-roll 16 KB、雲端 JSON 10 KB、SD chunk 4 KB；
  已知固定約 0.9 MB、暫態峰值約 1.5 MB 量級，另加 ESP-SR/AFE
  模型工作區（`AFE_MEMORY_ALLOC_MORE_PSRAM`，實際量待上機
  以 `Boot memory` PSRAM free/min 為準）。
- 任務 stack（內部 SRAM）合計約 47 KB：net 8 KB、voice_cloud
  8 KB、SR detect 8 KB、SR feed 6 KB、sensor_hub 5 KB、
  sr_bridge 5 KB、audio_io/tx 各 4 KB、recorder writer 4 KB、
  button/OLED 各 3 KB（另有系統/Wi-Fi/HTTP 任務未列）。
- 以上是靜態預算，不證明 2 小時水位；第 3 節上機量測才算數。

## 6. 記錄表（執行時填）

| 項目 | 日期 | 結果 | log 檔案/備註 |
|---|---|---|---|
| Unity 全案例（含 phase6） | | | |
| 拔電 ×5 | | | |
| 無 SD 對話 | | | |
| 長效 2 小時（SRAM min / PSRAM 起訖） | | | |
