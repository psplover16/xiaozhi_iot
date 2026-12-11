# xiaozhi_iot

ESP32-S3 桌面智慧終端（感測歸檔、OLED、離線喚醒/命令、雲端語音與
感測補傳）。施工依據為 `Specification/tasks.md`（58 項）；文件優先
順序與決策紀錄見該檔開頭，舊規格獨有功能不自動加回。

## 現況（2026-12-12）

- Phase 0～6 與 G-01～G-12 已實作並逐項本地 commit（`feature/muse_v1`），
  `idf.py build` 0 warning、host 測試與 backend pytest 通過。
- **尚未驗證**：Unity 上機實跑、拔電/無 SD 對話/2 小時長效
  （步驟見 `ACCEPTANCE_CHECKLIST.md`）、真實後端部署與裝置連線。
  因此 `tasks.md` 勾選維持原樣（已勾選 10、未勾選 48），
  未勾選不代表未實作，勾選也不代表已上硬體驗證。
- 目標已鎖定 ESP32-S3-N16R8：`sdkconfig.defaults` 設
  `CONFIG_IDF_TARGET="esp32s3"`、16MB Flash、Octal PSRAM 80 MHz；
  2026-12-12 全量重建 0 warning，bin 0x20B010（app 分區 49% free）。

## 目錄

- `main/`、`components/`：ESP-IDF v6.1.1 韌體（自寫 .c/.h 皆 ≤300 行；
  第三方 `dr_mp3.h` 除外）。Unity 案例在各 component 的 `test/`，
  開機按住 GPIO 1 >300 ms 進選單。
- `backend/`：G-06B 後端 MVP（FastAPI + SQLite），啟動與部署選項
  見 `backend/README.md`；語音端點目前為明確 501 stub。
- `host_tests/`：純邏輯長效/壓力模擬，`./host_tests/run_stress.sh`。
- `ACCEPTANCE_CHECKLIST.md`：T-06-05 硬體驗收步驟與判讀標準。
