# 小智 AIoT 專案：架構重構與全功能升級實作任務清單（`tasks.md` v2）

> **文件狀態**：本文件為 2026-12-11 依 Lin 決策與唯讀程式碼盤點結果修訂的新版 `tasks.md`，已由 Lin 核准並寫入 `feature/muse_v1`，取代舊版任務清單作為後續施工依據。
>
> **文件優先順序**：`tasks.md` ＞ `確認所有決策.md` ＞ `全專案代碼審查報告.md` ＞ `最新系統規格書.md`。四份文件誕生順序由新到舊依序為 `tasks.md`、`確認所有決策.md`、`全專案代碼審查報告.md`、`最新系統規格書.md`；名稱為「最新系統規格書」者實際上最舊。衝突時以較新文件為準；較新文件未定義時才往下參考。舊規格有、但後續文件未保留的功能，先視為已排除或延後，不自動加回來；只有「不補就無法正確施工」的銜接缺口才新增 G 任務。
>
> **任務總數**：原 45 項（T 任務）＋新增 13 項（G-01～G-05、G-06A、G-06B、G-07～G-12）＝**58 項**。勾選狀態保留原樣：**已勾選 10 項、未勾選 48 項**。新增 G 任務全部未勾選。
>
> **施工原則**：一次施工一項任務；未經 Lin 同意不 commit、不建立 PR、不存取其他儲存庫或 `main`／`dev/v1`。（2026-12-11 後續授權更新：Lin 已授權在 `feature/muse_v1` 範圍內嚴謹模式自動連續施工、逐任務本地 commit、每 3 任務通知不停下，累積變更待 Lin 一次核准推送；取代原「每 Phase 停下確認／逐次詢問 commit」。）

## 決策紀錄（2026-12-11，Lin 核准）

未來開發者不得只看單一任務文字而忽略以下跨任務決策；若任務文字與本節衝突，先停下確認並修訂文件，不得自行猜測。

1. **13 題決策**：幾乎全選修訂後 A，僅第 7 題 SGP41 警告選 B。
2. **缺口補充原則（第 3 題）**：只補「不補就無法正確施工」的缺口，並把理由、依賴、做法、邊界與驗收具體寫入本文件，讓未來開發者知道當初考量；不把舊規格全部功能自動加回來。
3. **設定**：以原 `tasks.md` 的 `sys_config_t` 為主，只補內部必要缺口（版本、Token、SGP41 警告欄位等）；實際 Web 欄位數以本版列舉為準，不再硬湊「17 項」。
4. **SGP41 採樣（第 6 題）**：Gas Index 底層固定每 1 秒採樣；Web 顯示「SGP41 採樣間隔：1 秒（固定）」且為 readonly／disabled；後端必須忽略或校正被竄改的提交值並強制 1 秒。SHT41、GY-30 與日誌歸檔週期依設定值。
5. **SGP41 警告（第 7 題選 B）**：要做警告功能，細部可由 Web 調整且須有合理預設：VOC 門檻預設 250、NOx 門檻預設 100、警示音預設開啟且可關閉、警示音冷卻預設 10 分鐘；遲滯固定 10%（解除門檻為觸發門檻的 90%，預設 VOC 225、NOx 90）；OLED 警告不受警示音開關影響，超標期間持續顯示。
6. **EEPROM 資料安全**：不覆寫未同步資料；達警告門檻嘗試轉存 SD；真正寫滿時停止接受新的離線紀錄並持續警告；轉存或上傳成功後以 NVS synced watermark（`seq_epoch`、`last_synced_seq`、`last_flushed_seq`）標記已處理範圍，不逐筆改寫 EEPROM、不逐頁全擦除；watermark 只在 SD 落盤驗證或雲端 ACK 成功後更新，遺失或損壞時保守視為未同步並允許重傳去重。開機接續最大 `seq_id`，不得每次從 0 開始；`seq_id` 由 65535 回到 0 時 `seq_epoch` 加 1。
7. **按鍵**：短按放開判定，播音中優先 Barge-in；1.5～3 秒為無效區；按住 3～10 秒後放開才切換 Web 模式；按住滿 10 秒直接進入原廠復原，不先切換 Web；開機手勢與日常手勢分離。
8. **AP／Web 模式**：`Xiaozhi-Setup` 開放熱點與 APSTA；首次配網／原廠復原後不套用 5 分鐘逾時；日常手動開啟後 5 分鐘無實際操作自動關閉；Dashboard 背景輪詢不重置逾時；儲存成功立即關閉熱點。
9. **OLED 調光**：三級對比度 `<20 lux: 0x10`、`20～300 lux: 0x7F`、`>300 lux: 0xFF`，並加遲滯避免門檻附近抖動；不採舊規格線性映射。
10. **SD 同步備份**：`.synced` 同日多次同步以序號避碰撞（`.synced`、`_2.synced`、`_3.synced`…）；SD 剩餘空間低於 `sd_warn_free_mb`（預設 100 MB，Web 可調 50～1000 MB）時只刪最舊 `.synced`；永不自動刪除未同步 `.bin` 或錄音檔。SD log 固定採 raw fixed-size records：每筆 32 bytes 直接 append、不加 batch header，尾端不足 32 bytes 視為斷電殘留並忽略、記錄警告。
11. **錄音**：固定 WAV、固定路徑 `/sdcard/rec/`，單次上限依設定；本版不做 MP3 錄音、不開放路徑自訂。
12. **雲端 G-06**：拆為 G-06A（先定協定與裝置端）與 G-06B（後端 MVP 之後再做，不阻擋裝置開發）。`server_url` 明確定義為可由 Web 更換的 **API Base URL**；端點固定為 `POST {server_url}/v1/records/batch` 與 `POST {server_url}/v1/voice/chat`；Token 欄位為 `char cloud_token[128]`（最多 127 字元，建議使用 32～64 字元隨機 Token），Web 遮罩並提供測試連線，後端只保存 Token 雜湊；Device ID 由 ESP32-S3 eFuse MAC 產生，格式 `xiaozhi-aabbccddeeff`，Web／Dashboard 唯讀，原廠復原不改變。請求帶 `Authorization: Bearer <token>` 與 `X-Device-Id`。感測批次採 JSON v1（`schema_version`、`device_id`、`batch_id`、`seq_epoch`、`seq_from`、`seq_to`、`record_count`、`records[]`），每批最多 50 筆，送出前驗證本地 record CRC32；ACK 回 `accepted_from`／`accepted_to`／`accepted_count`，只標記 ACK 範圍；ACK 遺失可冪等重傳，後端以 `(device_id, seq_epoch, seq_id)` 唯一限制去重；雲端關閉或 URL 為空時不上傳、不刪資料。後端 MVP 只做接收、驗 Token、入庫、ACK；技術棧現在不鎖定，只定義 API 契約與驗收，G-06B 施工前再選型（預設建議 Python FastAPI＋SQLite，正式多使用者再評估 PostgreSQL）；語音 AI 與儀表板後續擴充。

## 2026-12-12 施工現況（已實作未勾選，不得誤讀為已驗證）

- Phase 0～6 與 G-01～G-12 全部已實作並逐項本地 commit 至 `feature/muse_v1`
  （含 G-06B 後端 MVP FastAPI＋SQLite、T-06-05 驗收準備、G-11 拆分收尾、G-12 文件更正）；
  每項 `idf.py build` 0 warning、host 測試通過、backend pytest 通過，Unity 案例編入韌體。
- **勾選維持原樣（已勾選 10、未勾選 48）**：未勾選項多為「已實作、待硬體驗證」，
  不是未施工；原已勾選 10 項中 6 項的部分符合問題已由對應 G 任務處理，但同樣待上機確認。
- **尚未驗證、不得宣稱通過**：Unity 上機實跑、拔電 5 次、無 SD 對話、2 小時長效
  （SRAM min >2 KB / PSRAM 洩漏）、感測器實測、真實後端部署與裝置連線、語音往返。
  驗收步驟與判讀標準見 repo 根目錄 `ACCEPTANCE_CHECKLIST.md`。
- 目標已鎖定 ESP32-S3-N16R8（2026-12-12 修正）：`sdkconfig.defaults` 設 `CONFIG_IDF_TARGET="esp32s3"`、16MB Flash、Octal PSRAM 80 MHz；`idf.py set-target esp32s3` 全量重建 exit 0、0 warning，bin 0x20B010（app 分區 49% free、DIRAM remain 140,734 B）。PSRAM 實際容量/模式待上機 log 確認。
- G-12 核對結論（2026-12-12）：SGP41 conditioning 0x2612／measure 0x2619、Gas Index 為
  自製 float adaptive baseline（非官方演算法）、有效指數 1～500（無效 0xFFFF）、
  密碼/Token 只回 has_pass/has_token 遮罩語意、I2S RX 為 INMP441 32-bit stereo slot
  取高 16 位、sensor hub Core 0／audio+SR Core 1、EEPROM 1024 筆（舊 1984/2040 為錯誤常數）、
  SD 單一目錄 `/sdcard/logs` raw 32-byte records、TTS 走 PSRAM 不強制寫 SD、
  SGP41 警告預設 VOC 250／NOx 100／遲滯 10%／冷卻 10 分鐘、`server_url` 為 API Base URL
  （`/v1/records/batch`、`/v1/voice/chat`、`/v1/health`）、音量單一真相
  `sys_config.system_volume` 預設 70%。舊規格的 TTS 存 SD、線性調光、MP3 錄音、
  DHT22、CRC16 紀錄校驗均已排除，程式與註解不得再引用為施工依據。

## 2026-12-11 唯讀盤點狀態（不得誤讀勾選）

- 盤點基準：`psplover16/xiaozhi_iot` 的 `feature/muse_v1`，commit `68d51df020b0d43c79f3d0a1cbd798f0536ceac7`；報告為 `inventory_report.md`（本地盤點報告，不在 repo 內）。
- 原已勾選 10 項中，程式碼層面 **4 項符合、6 項部分符合**：
- 符合：T-00-02、T-00-04、T-00-05、T-01-02。
- 部分符合：T-00-01、T-00-03、T-00-06、T-01-01、T-01-03、T-01-04。
- 本版保留原勾選狀態是為了保留歷史，不代表部分符合項目已完成；其保留問題由對應 G 任務與修訂後任務文字處理，施工前須逐項確認。
- **未驗證**：盤點未執行 `idf.py build`、未跑 Unity、未上硬體。任何「編譯通過／測試 100% 通過／實測成功」在實際執行並記錄結果前都只是驗收目標，不得寫成已通過。
- 已知新舊架構並存：sensor hub 仍走舊路徑、EEPROM 仍用舊佈局、SD 寫讀目錄與格式不相容、設定雙來源、TTS 播放仍強制寫 SD、AP／按鍵仍是舊行為、12 個自寫檔案超過 300 行。詳見各 Phase 的盤點註記與 G 任務。

## 執行前必讀最高紅線（Definition of Done 通用準則）

1. **單檔行數硬性上限**：新增或修改之 `.c`、`.h` 檔案**嚴格限制 $\le 300$ 行**；超出行數必須合理拆分子模組，嚴禁省略實作細節或留下 `TODO` 空殼。
2. **純 ESP-IDF v6.1.1（C11）現代驅動**：全面採用新版驅動 API（`driver/i2c_master.h`、`driver/i2s_std.h`、`esp_timer.h`、`esp_sntp.h`），嚴禁引入 Arduino 庫或舊版 Legacy 棄用 API。
3. **模組解耦與核心隔離**：
   * 音訊引擎（`audio_engine`）與語音辨識釘選 **Core 1**。
   * 網路通訊（`net_manager`）、Web 服務與感測採樣中樞釘選 **Core 0**。
   * 模組間嚴禁循環 `#include`，跨模組狀態共享一律透過 `system_types.h` 快照與 Hook 回調函式傳遞。
4. **記憶體配置分工紅線**：
   * 512KB 環形滑動統計緩衝、音訊預錄緩衝（500ms）與錄音串流緩衝**必須強制配置於 Octal PSRAM（`MALLOC_CAP_SPIRAM`）**。
   * DMA 傳輸描述符與中斷臨界區緩衝必須配置於內部 SRAM（`MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA`）。
5. **編譯驗收標準**：每個任務完成後必須執行 `idf.py build` 確認零警告/零錯誤編譯通過，並通過對應 Unity 單元測試。第一次施工前先建立編譯與 Unity 基線；若基線本身失敗，先記錄並區分既有問題與新改動問題。未實際執行前不得勾選或宣稱通過。
6. **資料安全紅線**：未取得明確成功確認（SD 落盤驗證或雲端 ACK）前，不得刪除、失效或覆寫未同步感測資料；重傳必須可冪等，不得因 ACK 遺失產生不可辨識的重複資料。
7. **設定單一真相**：`sys_config_t`（NVS）為系統設定單一真相；不得再新增與其重疊的 NVS／EEPROM 設定來源。音量、cloud 開關、感測週期等只能有一個權威值。

---

## 階段導航與執行里程碑（Milestones）

```
Phase 0：核心資料結構、設定版本與硬體抽象層標準化 (T-00-01 ~ T-00-06, G-01, G-11)
Phase 1：感測器驅動、seq/CRC 統一與非同步採樣中樞 (T-01-01 ~ T-01-07, G-02)
Phase 2：EEPROM 不覆寫狀態機、SD 交易轉存與雙模歸檔 (T-02-01 ~ T-02-07, G-03 ~ G-05)
Phase 3：音訊引擎、TTS PSRAM 播放、預錄緩衝與獨立 WAV 錄音 (T-03-01 ~ T-03-07, G-07)
Phase 4：OLED 三段視覺、三級調光與 SGP41 警告顯示 (T-04-01 ~ T-04-07, G-08)
Phase 5：APSTA、按鍵/AP 狀態機、Web 設定、雲端協定裝置端 (T-05-01 ~ T-05-06, G-06A, G-09, G-10)
Phase 6：ACK 補傳排空、NTP、整機聯調、後端 MVP 與文件更正 (T-06-01 ~ T-06-05, G-06B, G-12)
建議施工順序：G-01/G-02 → T-01-05~07 → G-03~G-05/Phase 2 → G-07/Phase 3 → Phase 4/G-08 → G-09/G-10/G-06A/Phase 5 → Phase 6；G-06B 不阻擋裝置開發；G-11 在各 Phase 修改超限檔案前先行；G-12 隨各任務同步更正、Phase 6 收尾確認。
```

---

## Phase 0：核心資料結構、系統配置與硬體抽象層標準化

- [X] **T-00-01：定義 32-Byte 頁對齊二進位日誌結構體 (`sensor_record_t`)**（盤點：部分符合；CRC16 union、DHT22 alias、舊 mode mask 與舊 EEPROM 1984 筆常數待 G-02／G-03 清理）
  - **依賴項目**：無（全專案最優先基礎）
  - **目標檔案**：修改 `components/board_config/include/system_types.h`（第 1 部分，$\le 100$ 行）
  - **函式與資料簽章**：
    ```c
    typedef struct __attribute__((packed)) {
        uint32_t timestamp;        // 4B: UNIX 秒級時間戳
        uint16_t seq_id;           // 2B: 單調遞增流水號 (0~65535, 二分搜尋與斷電防呆)
        int16_t  temperature;      // 2B: 溫度 (實際值 x 10, 如 265 代表 26.5°C)
        uint16_t humidity;         // 2B: 相對濕度 (實際值 x 10, 如 550 代表 55.0%)
        uint32_t lux;              // 4B: 光照強度 (lux)
        uint16_t voc_index;        // 2B: SGP41 VOC 指標 (0~500)
        uint16_t nox_index;        // 2B: SGP41 NOx 指標 (0~500)
        uint16_t peak_voc;         // 2B: 該 60 秒視窗內之最高 VOC 峰值
        uint16_t status_flags;     // 2B: 狀態旗標 (感測器在線、網路在線、校時標記)
        uint8_t  reserved[6];      // 6B: 保留欄位 (供未來擴充或對齊填充)
        uint32_t crc32;            // 4B: 整筆資料的 CRC32 校驗碼
    } sensor_record_t;
    ```
  - **具體做法**：
    1. 在 `system_types.h` 定義上述緊湊結構體，並在下方加入靜態編譯斷言：
       `_Static_assert(sizeof(sensor_record_t) == 32, "sensor_record_t must be exactly 32 bytes");`
    2. 定義狀態旗標遮罩：`REC_FLAG_SHT41_VALID (1<<0)`、`REC_FLAG_SGP41_VALID (1<<1)`、`REC_FLAG_GY30_VALID (1<<2)`、`REC_FLAG_RTC_SYNCED (1<<3)`、`REC_FLAG_NET_ONLINE (1<<4)`。
  - **邊界處理**：感測器讀取無效時填入預設非法標記值：無效溫度 `((int16_t)0x7FFF)`、無效濕度 `((uint16_t)0xFFFF)`、無效 VOC/NOx `((uint16_t)0xFFFF)`。
  - **驗收標準**：`idf.py build` 編譯通過，`sizeof(sensor_record_t)` 精確等於 32 Bytes。

- [X] **T-00-02：定義執行緒安全感測器即時快取結構體 (`sensor_live_cache_t`)**（盤點：符合；sensor hub 串接屬 T-01-05）
  - **依賴項目**：`T-00-01`
  - **目標檔案**：修改 `components/board_config/include/system_types.h`（第 2 部分）
  - **函式與資料簽章**：
    ```c
    typedef struct {
        float    current_temp;       // 當前溫度 (°C)
        float    current_humi;       // 當前濕度 (% RH)
        uint32_t current_lux;        // 當前光照 (lux)
        uint16_t current_voc;        // 當前 VOC 指標 (0~500)
        uint16_t current_nox;        // 當前 NOx 指標 (0~500)
        uint16_t window_peak_voc;    // 本歸檔週期內最高 VOC
        uint16_t window_peak_nox;    // 本歸檔週期內最高 NOx
        uint32_t last_update_sht41;  // SHT41 最後更新時間戳
        uint32_t last_update_sgp41;  // SGP41 最後更新時間戳
        uint32_t last_update_gy30;   // GY-30 最後更新時間戳
        uint16_t sensor_status_mask; // 感測器在線遮罩
        SemaphoreHandle_t cache_mutex; // 讀寫保護互斥鎖
    } sensor_live_cache_t;
    ```
  - **具體做法**：
    1. 在 `system_types.h` 宣告此全域共享快取型別，專供 OLED 每秒刷新與 Web 即時讀取。
    2. 宣告快照安全複製輔助函式簽章：`void sensor_cache_copy_snapshot(const sensor_live_cache_t *src, sensor_live_cache_t *dst);`。
  - **邊界處理**：互斥鎖獲取逾時時間設為 50ms；若獲取逾時則回退使用前一次快照，保證 OLED 不掉幀。
  - **驗收標準**：結構體宣告完整，無編譯錯誤。

- [X] **T-00-03：擴展系統配置結構體 (`sys_config_t`) 與預設值定義**（盤點：部分符合；缺版本、Token、SGP41 警告欄位，reserved 含舊欄位，待 G-01）
  - **依賴項目**：`T-00-01`
  - **目標檔案**：修改 `components/board_config/include/system_types.h`（第 3 部分）
  - **函式與資料簽章**：
    ```c
    typedef enum {
        SD_SYNC_ACTION_DELETE = 0, // 策略 A：同步後刪除
        SD_SYNC_ACTION_KEEP   = 1  // 策略 B：同步後保留備份 (預設)
    } sd_sync_action_t;

    typedef struct __attribute__((packed)) {
        uint32_t magic;                  // 0x585A494F ("XZIO")
        char     wifi_ssid[32];          // Wi-Fi SSID
        char     wifi_pass[64];          // Wi-Fi 密碼
        char     server_url[128];        // API Base URL（Web 可更換；端點見 G-06A）
        char     ntp_server[64];         // NTP 伺服器 (預設 "time.stdtime.gov.tw")
        int8_t   timezone_offset;        // 時區 (預設 +8)
        uint16_t sht41_interval_sec;     // SHT41 週期 (預設 10s)
        uint16_t sgp41_interval_sec;     // SGP41 固定 1s（Web readonly，後端強制 1）
        uint16_t gy30_interval_sec;      // GY-30 週期 (預設 30s)
        uint16_t log_interval_sec;       // 日誌歸檔週期 (預設 60s)
        uint8_t  eeprom_warn_pct;        // EEPROM 滿載門檻 (預設 90)
        uint8_t  sd_sync_action;         // SD 留存策略 (預設 SD_SYNC_ACTION_KEEP)
        uint8_t  system_volume;          // 音量 (0~100%, 預設 70%)
        uint16_t record_max_minutes;     // 錄音單次上限 (預設 10 分鐘)
        uint8_t  auto_dimming_en;        // 自動調光開關 (預設 1)
        uint8_t  cloud_enabled;          // 雲端連線開關 (預設 1)
        uint8_t  reserved[14];           // 保留對齊
        uint32_t crc32;                  // 配置校驗碼
    } sys_config_t;
    ```
  - **具體做法**：
    1. 定義常數巨集 `SYS_CONFIG_DEFAULT_NTP "time.stdtime.gov.tw"`。
    2. 提供預設配置生成函式巨集或宣告：`void sys_config_load_defaults(sys_config_t *cfg);`。
  - **驗收標準**：`sizeof(sys_config_t)` 固定且校驗碼位於結構體尾部。

- [ ] **G-01：設定結構版本、Token 與 SGP41 警告欄位銜接**
  - **理由／背景**：T-05-03／04 要求 Token，但盤點顯示 `sys_config_t`、Web 與 HTTP headers 均無 Token；Lin 第 7 題選 B 需要警告欄位；目前無設定版本，改結構會破壞 NVS blob 相容性。設定另有 cloud 雙來源與 EEPROM config partition，必須先定單一真相，否則 Phase 5 無法正確施工。
  - **依賴項目**：T-00-03；Phase 5 施工前完成。
  - **目標檔案**：`components/board_config/include/system_types.h`、`components/board_config/system_types.c`、`components/net_manager/net_manager.c`（設定 load／save）、`components/net_manager/net_mode_ctrl.c`（cloud／Wi-Fi 開關雙來源）、`components/eeprom_blackbox/`（config partition 退場銜接，實際佈局遷移見 G-03）。
  - **具體做法**：
    1. 新增設定版本欄位與遷移／失效重建策略：舊 NVS blob 可遷移時保留 Wi-Fi／`server_url`；不可遷移時明確重建預設並記錄原因，不得把舊 bytes 當新結構解讀。
    2. 新增 Token 欄位 `char cloud_token[128]`（最多 127 字元含結尾 NUL 佔 128 bytes；建議使用 32～64 字元隨機 Token），並在 header 定義常數與測試；Token 為空允許區網測試但 Web 須警告，正式雲端應設定 Token。
    3. 新增 SGP41 警告欄位：VOC 門檻預設 250、NOx 門檻預設 100、警示音預設開啟、冷卻預設 10 分鐘；遲滯固定 10%，解除門檻為觸發門檻的 90%（預設 VOC 225、NOx 90），不新增 Web 欄位。
    4. 首次開機或 NVS 無效時呼叫 `sys_config_load_defaults()`，廢除舊式 default（sample interval 30、EEPROM warn 80 等）；預設含 NTP `time.stdtime.gov.tw`、SHT41 10 秒、SGP41 1 秒、GY-30 30 秒、log 60 秒、EEPROM warn 90%、volume 70、record max 10 分鐘、`sd_warn_free_mb` 100 MB（Web 可調 50～1000 MB）。
    5. `server_url` 定義為 API Base URL；`sgp41_interval_sec` 載入與儲存時後端強制為 1。
    6. cloud／Wi-Fi 開關與音量改以 `sys_config_t` 為單一真相；EEPROM config partition 只保留遷移期讀取或直接退場，策略須與 G-03 一致。
  - **邊界處理**：Token 為空時雲端請求的行為見 G-06A；設定 CRC 錯誤、長度不符、版本未知時不得使用半套設定；警告門檻與冷卻須有合法範圍（Web validation 見 G-10）。
  - **驗收標準**：舊設定升級後 Wi-Fi／Base URL 不遺失或明確重建；Token 不回傳明文；警告預設 250／100／開／10 分鐘正確；竄改 SGP41 interval 後仍為 1 秒；重開機設定還原；編譯與對應 Unity 實跑通過並記錄。

- [X] **T-00-04：硬體安全腳位宏全面更新 (`board_config.h`)**（盤點：符合）
  - **依賴項目**：`T-00-01`
  - **目標檔案**：修改 `components/board_config/include/board_config.h`（$\le 100$ 行）
  - **具體做法**：
    1. 更新 I2S 麥克風腳位：`BOARD_PIN_I2S_MIC_BCLK (4)`、`BOARD_PIN_I2S_MIC_WS (5)`、`BOARD_PIN_I2S_MIC_DIN (6)`。
    2. 更新 I2S 揚聲器腳位：`BOARD_PIN_I2S_SPK_BCLK (15)`、`BOARD_PIN_I2S_SPK_LRC (16)`、`BOARD_PIN_I2S_SPK_DOUT (7)`（徹底刪除 GPIO 38 定義）。
    3. 更新實體按鍵：`BOARD_PIN_MODE_BTN (1)`。
    4. 更新 I2C 匯流排：`BOARD_PIN_I2C_SDA (8)`、`BOARD_PIN_I2C_SCL (9)`。
    5. 更新 SD 卡 SPI：`BOARD_PIN_SD_CS (10)`、`BOARD_PIN_SD_MOSI (11)`、`BOARD_PIN_SD_CLK (12)`、`BOARD_PIN_SD_MISO (13)`。
    6. 新增 I2C 7-bit 位址：`I2C_ADDR_SHT41 (0x44)`、`I2C_ADDR_SGP41 (0x59)`。
  - **驗收標準**：引腳定義無任何重複或衝突，完全避開 ESP32-S3 Strapping 引腳（0, 3, 45, 46）與 Octal PSRAM 引腳（33~37）。

- [X] **T-00-05：拔除無效背光 PWM 電路與清理 BSP 介面 (`board_bsp.c`)**（盤點：符合；main.c 過時 GPIO 2 LEDC 註解待 G-12 更正）
  - **依賴項目**：`T-00-04`
  - **目標檔案**：
    - 修改 `components/board_bsp/board_bsp.c`（$\le 200$ 行）
    - 修改 `components/board_bsp/include/board_bsp.h`（$\le 50$ 行）
  - **具體做法**：
    1. 從 `board_bsp.h` 移除 `esp_err_t board_set_backlight(uint8_t duty);` 介面宣告。
    2. 從 `board_bsp.c` 徹底刪除 LEDC 定時器與通道配置代碼（移除原 GPIO 2 相關邏輯）。
    3. 保留 `GPIO 1` 按鍵輸入初始化（`gpio_config_t`，啟用 `GPIO_PULLUP_ONLY`，中斷或電平讀取）。
  - **驗收標準**：編譯通過，專案不再引用任何 LEDC 驅動模組。

- [X] **T-00-06：Phase 0 單元測試：記憶體對齊、CRC32 與腳位完整性驗證**（盤點：部分符合／待驗證；測試程式存在，未編譯、未跑 Unity）
  - **依賴項目**：`T-00-01` ~ `T-00-05`
  - **目標檔案**：新增/修改 `components/board_bsp/test/test_board_bsp.c`（$\le 150$ 行）
  - **具體做法**：
    1. 實作 `TEST_CASE("sensor_record_t 32B alignment and CRC32 test")`：宣告實例，填入測試數據，計算 CRC32，竄改任一 Byte 斷言校驗失敗。
    2. 實作 `TEST_CASE("sys_config_t defaults test")`：檢查載入預設值後各欄位符合規格（如 NTP 伺服器名稱、90% 警戒門檻）。
    3. 實作 `TEST_CASE("GPIO 1 button read test")`：驗證 `board_btn_is_pressed()` 正常讀取。
  - **驗收標準**：實際執行 `idf.py build` 零錯誤，開機測試選單可見此 3 個測試項目且 Unity 實跑 100% 通過並記錄結果；未執行前不得宣稱通過。

- [ ] **G-11：超限檔案拆分前置任務（各 Phase 施工前分別執行）**
  - **理由／背景**：盤點有 12 個自寫檔案超過 300 行紅線：`sd_media.c` 757、`eeprom_blackbox.c` 480、`net_mode_ctrl.c` 449、`oled_ui.c` 387、`net_manager.c` 366、`audio_tx_ctrl.c` 345、`app_storage_sync.c` 332、`sr_engine.c` 331、`audio_engine.c` 322、`app_media_voice.c` 318、`voice_cloud.c` 313、`web_api.c` 304。直接在超限檔案上改功能會違反 Definition of Done，也讓 review 與回歸測試困難。第三方 `dr_mp3.h` 不在此列。
  - **依賴項目**：不一次全拆；每個 Phase 修改到超限檔案前，先完成該檔案的拆分子項。
  - **目標檔案**：上述超限檔案及其 `CMakeLists.txt`、header 與對應 test。
  - **具體做法**：拆分時只搬移與封裝，不同時改行為；新檔案各自 ≤300 行；同步更新 CMake 與 include；每拆一個檔案就跑編譯與對應 Unity 並記錄基線差異。
  - **邊界處理**：若拆分必然牽動行為變更，先停下拆成獨立任務，不得把重構與功能混在同一批無法驗證的修改中。
  - **驗收標準**：被修改檔案均 ≤300 行；拆分前後行為不變；編譯與對應 Unity 實跑通過。

---

## Phase 1：感測器驅動升級與非同步解耦採樣中樞

- [X] **T-01-01：廢棄舊版 DHT22 驅動並清理元件相依**（盤點：部分符合；driver 已移除，DHT22 alias 與舊引用待 G-02 清理）
  - **依賴項目**：`T-00-04`
  - **目標檔案**：
    - 刪除或清空 `components/env_sensors/dht22.c` 及 `dht22.h`
    - 修改 `components/env_sensors/CMakeLists.txt`
  - **具體做法**：
    1. 移除 `esp_rom_delay_us` 單匯流排 bit-banging 讀取代碼。
    2. 從 `CMakeLists.txt` 的 `SRCS` 清單中移除 `dht22.c`。
  - **驗收標準**：編譯無找不到 `dht22.h` 的殘留報錯。

- [X] **T-01-02：實作 Sensirion SHT41 I2C 溫濕度驅動與 CRC8 校驗 (`sht41.c`)**（盤點：符合／待實測；尚未串接 sensor hub，連續 50 次未實測）
  - **依賴項目**：`T-01-01`
  - **目標檔案**：
    - 新增 `components/env_sensors/include/sht41.h`（$\le 70$ 行）
    - 新增 `components/env_sensors/sht41.c`（$\le 220$ 行）
    - 修改 `components/env_sensors/CMakeLists.txt`
  - **函式簽章**：
    ```c
    esp_err_t sht41_init(void);
    esp_err_t sht41_read(float *out_temp, float *out_humi);
    ```
  - **具體做法**：
    1. 發送高精度量測指令 `0xFD`，延遲 10ms。
    2. 透過 `board_i2c_read(0x44, rx_buf, 6)` 讀取 6 Bytes。
    3. 實作 Sensirion CRC8 校驗（多項式 $0x31$，初始值 $0xFF$）：分別校驗溫度與濕度 Word。
    4. 依公式計算：$T = -45.0f + 175.0f \times \frac{raw\_t}{65535.0f}$，$RH = -6.0f + 125.0f \times \frac{raw\_rh}{65535.0f}$。
  - **邊界處理**：將濕度限制在 `0.0f ~ 100.0f` 範圍內；若 I2C 無應答或 CRC 失敗，回傳 `ESP_ERR_INVALID_CRC` 並將輸出設為無效標記。
  - **驗收標準**：連續讀取 50 次成功率 100%，常溫常濕下數值在合理區間。

- [X] **T-01-03：實作 Sensirion SGP41 VOC/NOx 原始訊號驅動 (`sgp41.c`)**（盤點：部分符合；0x2612 conditioning、0x2619 measure raw）
  - **依賴項目**：`T-01-02`
  - **目標檔案**：
    - 新增 `components/env_sensors/include/sgp41.h`（$\le 80$ 行）
    - 新增 `components/env_sensors/sgp41.c`（$\le 240$ 行）
  - **函式簽章**：
    ```c
    esp_err_t sgp41_init(void);
    esp_err_t sgp41_measure_raw(float temp_c, float humi_rh, uint16_t *out_sraw_voc, uint16_t *out_sraw_nox);
    ```
  - **具體做法**：
    1. 將溫度與相對濕度轉為 SGP41 補償格式：
       - `ticks_humi = (uint16_t)(humi_rh * 65535.0f / 100.0f)`
       - `ticks_temp = (uint16_t)((temp_c + 45.0f) * 65535.0f / 175.0f)`
    2. 依盤點程式現況與 datasheet 流程區分指令：`0x2612` 用於 conditioning、`0x2619` 用於 measure raw；measure 時組裝指令與 2 組 Word+CRC8 補償參數發送至 I2C 位址 `0x59`。施工時須以 SGP41 datasheet 再次核對，不得照舊文字把 0x2612 當 raw 量測。
    3. 等待 50ms 測量轉換，讀取 6 Bytes 返回數據並驗證 CRC8，取出原始 `sraw_voc` 與 `sraw_nox`。
  - **驗收標準**：能穩定傳入當前溫濕度並正確讀回 16-bit 原始訊號。

- [X] **T-01-04：整合 Gas Index 演算法轉換 VOC 與 NOx 指標 (`sgp41_algo.c`)**（盤點：部分符合；float 自製 adaptive baseline，非官方／定點數，未固定 1 秒串接）
  - **依賴項目**：`T-01-03`
  - **目標檔案**：新增 `components/env_sensors/sgp41_algo.c`（$\le 280$ 行）
  - **函式簽章**：
    ```c
    void      sgp41_algo_init(void);
    esp_err_t sgp41_get_indices(float temp_c, float humi_rh, int32_t *out_voc_idx, int32_t *out_nox_idx);
    ```
  - **具體做法**：
    1. 明確記錄演算法來源：若沿用現有 float 自製 adaptive baseline，文件與程式註解不得宣稱等效 Sensirion 官方 Gas Index；若改用官方模組，須另行評估授權、記憶體與 1 秒採樣介面。
    2. 每 1 秒以取樣頻率呼叫一次，將原始 SRAW 訊號正規化並輸出：
       - `voc_index`：輸出範圍以實作與測試為準；盤點現況下限 1、上限 500，不得未驗證宣稱 0～500。
       - `nox_index`：輸出範圍以實作與測試為準；盤點現況下限 1、上限 500。
  - **邊界處理**：開機前 45 秒處於 Conditioning 預熱期，演算法平滑過渡，回傳初始基線值。
  - **驗收標準**：演算法記憶體開銷 $< 2\text{KB}$ RAM，輸出值穩定隨空氣品質變動。

- [ ] **G-02：`seq_id` 產生、開機接續與 CRC32 統一**
  - **理由／背景**：盤點顯示目前 `seq_id` 恆 0、sensor hub 只填 CRC16 union。EEPROM 二分搜尋、SD 排序、雲端 ACK／去重都依賴單調 seq 與 CRC32；不先統一，Phase 2 與 G-06A 都無法正確施工。
  - **依賴項目**：T-00-01、T-01-05、T-01-06；Phase 2 與 G-06A 施工前完成。
  - **目標檔案**：`components/board_config/include/system_types.h`、`components/sensor_hub/sensor_hub.c`、`components/eeprom_blackbox/`、`components/sd_media/`、`components/net_manager/sync_engine.c` 及仍引用 CRC16／DHT22 alias 的 OLED、PSRAM cache 與 test。
  - **具體做法**：
    1. 定義 seq 初始值與產生點：只有歸檔快照產生新 seq；重傳、轉存、補傳不得改 seq。
    2. 開機掃描 EEPROM 與 SD 未同步資料的最大 seq 並接續；掃描範圍、損壞紀錄跳過策略與耗時上限須寫入程式註解與測試。
    3. 明確定義 `uint16_t` overflow（65535→0）時的排序／ACK／去重語意；跨圈時 `seq_epoch` 加 1，G-06A JSON 與後端去重均帶 `seq_epoch`，不得假裝 seq 永遠單調。
    4. 所有 producer／consumer 統一 CRC32（前 28 bytes）；移除或封存 CRC16 union、`REC_FLAG_DHT22_VALID` 與舊 mode mask，解決 `REC_FLAG_NET_ONLINE` bit 重疊。
    5. 定義 CRC 失敗紀錄的跳過／修復策略，與 T-02-04 一致。
  - **邊界處理**：RTC 時間倒退或 NTP 校時跳變不得造成 seq 倒退；EEPROM／SD 全空、全損壞、只有 watermark 時，初始 seq 行為須明確；watermark 遺失或損壞時保守視為未同步。
  - **驗收標準**：重開機 seq 接續不重複；跨 65535 行為有測試；每筆 record CRC32 可驗證；新程式不再使用舊 alias；編譯與 Unity 實跑通過。

- [ ] **T-01-05：重構 `sensor_hub` 非同步採樣調度中樞 (`sensor_hub.c`)**
  - **依賴項目**：`T-00-02`, `T-01-02`, `T-01-04`, `G-01`, `G-02`
  - **目標檔案**：修改 `components/sensor_hub/sensor_hub.c`（$\le 280$ 行）
  - **函式簽章**：
    ```c
    esp_err_t sensor_hub_init(void);
    esp_err_t sensor_hub_get_live_cache(sensor_live_cache_t *out_cache);
    ```
  - **具體做法**：
    1. 建立獨立 FreeRTOS 任務 `sensor_hub_task`（優先級 5，釘選 Core 0）。
    2. 內部維護非同步計數器：
       - 每 1 秒（固定，不受 Web 設定改變）：讀取 SGP41；warmup／失效須標記供 G-08 避免誤報；讀取，更新 `current_voc`、`current_nox`，並若數值大於 `window_peak_voc` / `window_peak_nox` 則即時更新峰值。
       - 依 `sht41_interval_sec`（預設 10 秒）：讀取 SHT41；失敗沿用上次有效值並標記異常；讀取，更新 `current_temp`、`current_humi`，並將數值暫存供下一個 1 秒 SGP41 補償使用。
       - 依 `gy30_interval_sec`（預設 30 秒）：讀取 GY-30；失效時降級並標記狀態；讀取，更新 `current_lux`。
    3. 所有寫入操作受 `cache_mutex` 保護。
  - **驗收標準**：三個感測器互不干擾；互斥鎖鎖定時間每次 $< 1\text{ms}$。

- [ ] **T-01-06：實作 `sensor_hub` 歸檔快照打包器 (`sensor_hub.c`)**
  - **依賴項目**：`T-01-05`, `G-02`
  - **目標檔案**：修改 `components/sensor_hub/sensor_hub.c`（擴充打包函式）
  - **函式簽章**：
    ```c
    esp_err_t sensor_hub_build_record_snapshot(sensor_record_t *out_rec);
    ```
  - **具體做法**：
    1. 獲取 `cache_mutex`，讀取當前各項數據快照。
    2. 填入目前 UNIX 時間戳；`seq_id` 依 G-02 由開機接續的最大流水號遞增，不得恆為 0、不得每次開機從 0 開始。
    3. 填入溫濕光（數值放大 10 倍轉整數）、當前 VOC/NOx 以及視窗峰值 `peak_voc`。
    4. **原子化清空視窗峰值**：將 `window_peak_voc` 與 `window_peak_nox` 重置為當前值，開啟下一個歸檔週期（依 `log_interval_sec`，預設 60 秒）。
    5. 調用 `board_calc_crc32()` 計算前 28 Bytes，填入末尾 `crc32` 欄位。
  - **驗收標準**：產出的 `sensor_record_t` 大小為 32 Bytes，CRC32 校驗無誤，峰值重置正確。

- [ ] **T-01-07：Phase 1 感測中樞與溫濕度補償單元測試**
  - **依賴項目**：`T-01-01` ~ `T-01-06`
  - **目標檔案**：新增 `components/sensor_hub/test/test_sensor_hub.c`（$\le 180$ 行）
  - **具體做法**：
    1. 實作 Mock 感測器注入，測試當溫濕度變動時，SGP41 補償計算輸出是否同步改變。
    2. 測試歸檔週期（預設 60 秒）內若出現瞬間高濃度 VOC，歸檔打包時 `peak_voc` 是否正確捕捉到該最高值；另測 SGP41 固定 1 秒、SHT41／GY-30 依設定週期、感測器失效標記與 seq 接續（G-02）。舊測試以 Core 1／CRC16 為預期者須重寫。
  - **驗收標準**：單元測試 100% 通過。

---

## Phase 2：黑盒子儲存、開機二分搜尋與 SD 卡雙模歸檔

- [ ] **G-03：EEPROM 新佈局遷移與不覆寫未同步資料狀態機**
  - **理由／背景**：盤點顯示 EEPROM 仍用 1KB config partition、1984 筆舊容量，32-byte record 下資料區最多 992 筆，且 326-byte config primary／backup 重疊。Lin 決策要求不覆寫未同步、寫滿停止警告、成功後 synced watermark、開機接續最大 seq；原 T-02-01 的環形覆寫文字與此衝突，必須先定遷移與狀態機。
  - **依賴項目**：G-01、G-02、T-02-01～T-02-04。
  - **目標檔案**：`components/board_config/include/system_types.h`（EEPROM 常數）、`components/eeprom_blackbox/include/eeprom_blackbox.h`、`components/eeprom_blackbox/eeprom_blackbox.c`、`components/eeprom_blackbox/eeprom_search.c`（新增，見 T-02-03）、`main/app_storage_sync.c`。
  - **具體做法**：
    1. 定義舊資料遷移判定：可辨識舊佈局時保留／轉存／清除的條件與使用者可見警告；不可辨識時不得把舊 bytes 當新 record 上傳。
    2. 新佈局為整顆 32KB、1024 筆、每筆 32 bytes、每頁 2 筆；移除 config partition 與每寫一筆 persist config 的磨損行為。
    3. 實作 synced watermark：NVS 保存 `seq_epoch`、`last_synced_seq`、`last_flushed_seq`，只在 SD 落盤驗證或雲端 ACK 成功後更新；不逐筆改寫 EEPROM。watermark 更新中斷電、遺失或損壞時，開機保守視為未同步並允許重傳／重轉，靠後端去重與 SD seq 檢查避免不可辨識重複，不得遺失未確認資料。
    4. 達 `eeprom_warn_pct`（預設 90%，約 921 筆）警告並嘗試轉存；達 1024 筆且無法轉存時停止接受新的離線紀錄並持續警告，禁止環形覆寫未同步資料。
    5. 開機搜尋寫入端點、未同步筆數與最大 seq；與 T-02-03／T-02-04 的二分搜尋及損壞修復共用同一套判定。
  - **邊界處理**：無 SD、SD 滿、EEPROM 未接／I2C 失敗、watermark 寫入失敗、舊資料遷移中斷電，行為都須明確且不靜默遺失資料。
  - **驗收標準**：921 筆警告、1024 筆不覆寫、斷電重開可定位、已同步紀錄不誤判未同步、seq 接續正確；編譯與 Unity 實跑通過，斷電情境另列硬體驗證。

- [ ] **T-02-01：重構 EEPROM 32KB 全量空間與單頁 32B 寫入 (`eeprom_blackbox.c`)**
  - **依賴項目**：`T-00-01`, `T-01-06`, `G-02`, `G-03`, `G-11`（eeprom_blackbox.c 盤點 480 行，修改前先拆分）
  - **目標檔案**：
    - 修改 `components/eeprom_blackbox/include/eeprom_blackbox.h`（$\le 80$ 行）
    - 修改 `components/eeprom_blackbox/eeprom_blackbox.c`（$\le 250$ 行）
  - **函式簽章**：
    ```c
    esp_err_t eeprom_bb_init(void);
    esp_err_t eeprom_bb_push_record(const sensor_record_t *rec);
    uint16_t  eeprom_bb_get_count(void);
    void      eeprom_bb_reset_pointer(void);
    ```
  - **具體做法**：
    1. 徹底廢止舊版 0x0400 偏移量，起始位址改為 `0x0000`，最大筆數 `EEPROM_MAX_RECORDS = 1024`。
    2. 單筆寫入位址 `addr = write_idx * 32`。因 $32$ 被 $64$（頁大小）整除，每頁精確存放 2 筆，永不觸發晶片跨頁回捲（Roll-over）。
    3. 調用 `board_i2c_write` 寫入 32 Bytes 後延遲 5ms（等待晶片內部硬體寫入週期 $t_{WR}$）。
    4. 遞增 `write_idx`；只有在目標位置為空白或已失效（已轉存／已 ACK）時才可寫入。未同步資料佔滿 1024 筆時回傳明確錯誤並警告，**禁止**以 `% 1024` 環形覆寫未同步紀錄。
  - **驗收標準**：單次寫入耗時約 5~6ms，I2C 匯流排鎖定時間最短。

- [ ] **T-02-02：實作 EEPROM 水位追蹤與 90% 門檻告警機制 (`eeprom_blackbox.c`)**
  - **依賴項目**：`T-02-01`
  - **目標檔案**：修改 `components/eeprom_blackbox/eeprom_blackbox.c`
  - **函式簽章**：
    ```c
    bool eeprom_bb_is_warn_threshold_reached(void);
    ```
  - **具體做法**：
    1. 維護有效資料計數 `total_records_count`。
    2. 當 `total_records_count >= (EEPROM_MAX_RECORDS * sys_cfg.eeprom_warn_pct / 100)`（預設 921 筆）時，觸發警告事件回調，通知 OLED 與 Web 顯示 `!90%` 警報。
    3. 當筆數達 1024（100% 滿載）時觸發轉存 SD 嘗試；轉存失敗則停止接受新的離線紀錄並持續警告，不得覆寫未同步資料（見 G-03／G-04）。
  - **驗收標準**：筆數達到 921 筆時精確觸發告警，未達門檻不誤報。

- [ ] **T-02-03：實作開機二分搜尋寫入端點演算法 (`eeprom_search.c`)**
  - **依賴項目**：`T-02-01`
  - **目標檔案**：
    - 新增 `components/eeprom_blackbox/eeprom_search.c`（$\le 200$ 行）
    - 修改 `components/eeprom_blackbox/CMakeLists.txt`
  - **函式簽章**：
    ```c
    esp_err_t eeprom_find_write_head(uint16_t *out_write_idx, uint16_t *out_total_count);
    ```
  - **具體做法**：
    1. 實作單筆讀取與校驗：讀取 32 Bytes，檢查是否全為 0xFF（空白頁），並比對 CRC32。
    2. 讀取 Index 0 與 Index 1023：
       - 若 Index 0 無效：晶片全空，`write_idx = 0, count = 0`。
       - 若 Index 0 有效且 Index 1023 無效：尚未寫滿一輪，二分搜尋找出空白端點。
       - 若 Index 0 與 Index 1023 皆有效：結合 synced watermark 與 seq 斷層判定寫入端點；seq 已跨 65535 溢位時依 G-02 定義處理，不得只靠 `seq_id[mid] > seq_id[mid+1]` 猜測。
    3. 最大迭代次數限制為 $\le 10$ 次，開機耗時 $< 10\text{ms}$。
  - **驗收標準**：全晶片零固定頁磨損，開機瞬間正確恢復寫入索引與歷史總筆數。

- [ ] **T-02-04：實作 EEPROM 斷電損壞記錄修復與平滑容錯**
  - **依賴項目**：`T-02-03`
  - **目標檔案**：修改 `components/eeprom_blackbox/eeprom_search.c`
  - **具體做法**：
    1. 若在二分搜尋時遇到 CRC32 損壞記錄（因上一次剛好在 5ms 寫入中途斷電）：
    2. 自動向前搜尋 1~2 筆尋找最後合法記錄，將寫入指針定位在損壞位置進行覆蓋修復，防止整張表失效。
  - **驗收標準**：人工模擬寫入半截斷電壞軌，重開機自動修復並繼續正常寫入。

- [ ] **T-02-05：實作 SD 卡按日附加歸檔機制 (`sd_media_logger.c`)**
  - **依賴項目**：`T-00-01`
  - **目標檔案**：
    - 新增 `components/sd_media/include/sd_media_logger.h`（$\le 80$ 行）
    - 新增 `components/sd_media/sd_media_logger.c`（$\le 220$ 行）
    - 修改 `components/sd_media/CMakeLists.txt`
  - **函式簽章**：
    ```c
    esp_err_t sd_media_append_records(uint32_t date_yyyymmdd, const sensor_record_t *records, size_t count);
    ```
  - **具體做法**：
    1. 依傳入日期格式化檔名：`/sdcard/logs/%08lu.bin`。
    2. 若目錄 `/sdcard/logs` 不存在，自動呼叫 `f_mkdir()` 建立。
    3. 以 `"ab"`（附加二進位）模式開啟檔案，依 G-05 定案的 raw fixed-size records 格式寫入（每筆 32 bytes、不加 batch header）並 `fsync()` 落盤、read-back verify。
  - **邊界處理**：若未插 SD 卡或卡已寫滿，立即回傳 `ESP_ERR_NOT_FOUND`，保護資料不遺失並禁止清空 EEPROM。
  - **驗收標準**：多次啟動寫入同一天日誌，檔案尺寸平滑遞增，無舊資料被覆蓋。

- [ ] **T-02-06：實作 SD 卡日誌同步後雙模處置與容量滾動淘汰 (`sd_media_logger.c`)**
  - **依賴項目**：`T-02-05`, `T-00-03`
  - **目標檔案**：修改 `components/sd_media/sd_media_logger.c`
  - **函式簽章**：
    ```c
    esp_err_t sd_media_handle_sync_complete(uint32_t date_yyyymmdd);
    esp_err_t sd_media_purge_old_archives(uint32_t min_free_mb);
    ```
  - **具體做法**：
    1. 實作同步完成處置：
       - 若 `sys_cfg.sd_sync_action == SD_SYNC_ACTION_DELETE`：呼叫 `f_unlink()` 徹底刪除檔案。
       - 若 `sys_cfg.sd_sync_action == SD_SYNC_ACTION_KEEP`（預設）：改名為 `/sdcard/logs/YYYYMMDD.synced`；同日已存在時依序使用 `_2.synced`、`_3.synced`…，不得覆寫既有備份。
    2. 實作容量守護輪替：SD 可用空間低於 `sys_cfg.sd_warn_free_mb`（預設 100 MB，Web 可調 50～1000 MB）時，只刪除日期最舊的 `.synced` 檔案，直到高於門檻或無 `.synced` 可刪；**永不自動刪除未同步 `.bin` 或錄音檔**。
  - **驗收標準**：雙模切換行為精確；空間不足時能安全釋放容量。

- [ ] **G-04：EEPROM 整批轉存 SD 交易流程**
  - **理由／背景**：盤點顯示現有 flush 只用第一筆日期，跨日整批會進同一檔案；部分成功、fsync 後驗證、成功後失效與失敗回復均未定義。若直接照 T-02-05 施工，可能重複轉存或在未落盤時失效 EEPROM 資料。
  - **依賴項目**：G-03、T-02-05、G-05。
  - **目標檔案**：`main/app_storage_sync.c`（盤點 332 行，修改前依 G-11 拆分）、`components/eeprom_blackbox/`、`components/sd_media/sd_media_logger.c`（新增）。
  - **具體做法**：
    1. 依每筆紀錄日期（UTC+8）分組，逐組 append 到對應 `YYYYMMDD.bin`。
    2. 每組寫入後 `fsync` 並 read-back verify；全部成功後，才更新 synced watermark 的 `last_flushed_seq`。
    3. 任一組失敗時，只保留未成功部分為未同步；已成功組別不得在重試時重複 append 造成重複紀錄，須以 watermark 與 SD 既有 seq 範圍辨識。
    4. 定義 SD 不存在、空間不足、寫入中斷、轉存中斷電、重開機後重試的行為與警告。
  - **邊界處理**：跨日、跨 seq 溢位、EEPROM 中混有已由 watermark 標記與未同步紀錄、SD 檔案尾端截斷時，行為須明確。
  - **驗收標準**：跨日整批正確分檔；模擬中途失敗不遺失、不重複失效；無 SD 時 EEPROM 資料保留並警告；編譯與 Unity 實跑通過。


- [ ] **G-05：SD log 目錄、格式與 sync reader 統一**
  - **理由／背景**：盤點顯示寫入 `/sdcard/logs/YYYYMMDD.bin` 且含 batch header，sync 卻掃描 `/sdcard/sensor_offline` 並直接讀 raw record 陣列，目錄與格式雙重不相容，現有補傳鏈路無法閉合。
  - **依賴項目**：T-02-05、T-02-06、T-06-01；Phase 2 施工前先定案格式。
  - **目標檔案**：`components/sd_media/sd_media.c`／`sd_media_logger.c`、`main/app_storage_sync.c`、`components/net_manager/sync_engine.c` 及對應 test。
  - **具體做法**：
    1. 固定單一目錄 `/sdcard/logs/` 與單一格式並寫入 header 註解：純 raw `sensor_record_t` 陣列，每筆 32 bytes 直接 append、不加 batch header，每筆以 CRC32 自我驗證；檔案大小須為 32 的倍數，尾端不足 32 bytes 視為斷電殘留，讀取時忽略並記錄警告。不得同時保留 batch-header reader／writer；未來若改 record 格式，須以新目錄或新副檔名區分。
    2. 定義舊格式檔案相容、轉換或清除策略；不可辨識檔案不得被當成有效紀錄上傳，也不得靜默刪除未同步資料。
    3. sync reader 的 peek／ack 必須與 writer 格式一致；ack 只推進已確認範圍，重開機後不得因 RAM offset 遺失而重複刪除或遺失進度。
    4. `.synced` 同日序號、purge oldest `.synced`、永不刪未同步 `.bin`，與 T-02-06 一致。
  - **邊界處理**：損壞尾端、partial batch、空檔案、同日多批、空間不足時不得無限重試或整檔失效。
  - **驗收標準**：寫入檔可被 sync reader 正確 peek／ack；同日多次同步不碰撞；空間不足只刪最舊 `.synced`；損壞尾端有明確處理；編譯與 Unity 實跑通過。

- [ ] **T-02-07：Phase 2 儲存黑盒子與 SD 卡雙模單元測試**
  - **依賴項目**：`T-02-01` ~ `T-02-06`
  - **目標檔案**：新增 `components/eeprom_blackbox/test/test_eeprom_blackbox.c`（$\le 200$ 行）
  - **具體做法**：
    1. 測試寫入 100 筆資料，驗證二分搜尋快速回傳正確筆數。
    2. 模擬整批導出寫入 SD 卡，驗證跨日分組、`.synced` 同日序號、部分成功回復、synced watermark 與不覆寫未同步；舊測試的 80%／overflow flush 預期須依新決策重寫。
  - **驗收標準**：單元測試 100% 通過。

---

## Phase 3：音訊引擎升級、PSRAM 預錄緩衝與獨立 WAV 錄音

- [ ] **T-03-01：標準化 I2S 雙通道配置與 Core 1 排程 (`audio_engine.c`)**
  - **依賴項目**：`T-00-04`
  - **目標檔案**：
    - 修改 `components/audio_engine/include/audio_engine.h`（$\le 100$ 行）
    - 修改 `components/audio_engine/audio_engine.c`（$\le 280$ 行）
  - **函式簽章**：
    ```c
    esp_err_t audio_engine_init(void);
    i2s_chan_handle_t audio_engine_get_rx_chan(void);
    i2s_chan_handle_t audio_engine_get_tx_chan(void);
    ```
  - **具體做法**：
    1. 建立獨立的 I2S RX Channel（`i2s_channel_init_std_mode`，`BCLK=4, WS=5, DIN=6`，16kHz 立體聲）。盤點現況 RX 為 32-bit stereo；施工時須明確定義 INMP441 取樣格式與抽取單聲道方式，不得把文件寫成 16-bit 而與實作不一致（見 G-12）。
    2. 建立獨立的 I2S TX Channel（`BCLK=15, LRC=16, DOUT=7`，標準 Philips 模式）。
    3. 音訊處理主任務釘選於 **Core 1**。
  - **驗收標準**：I2S RX 與 TX 獨立時鐘運作，互不阻塞。

- [ ] **T-03-02：實作軟體數位防削波（Soft-Clipping）與 NVS 音量持久化 (`audio_volume.c`)**
  - **依賴項目**：`T-03-01`
  - **目標檔案**：
    - 新增 `components/audio_engine/audio_volume.c`（$\le 180$ 行）
    - 修改 `components/audio_engine/include/audio_engine.h`
  - **函式簽章**：
    ```c
    void      audio_volume_set(uint8_t volume_pct);
    uint8_t   audio_volume_get(void);
    void      audio_volume_apply_soft_clip(int16_t *samples, size_t count);
    ```
  - **具體做法**：
    1. 實作 0% ~ 100% 軟體增益衰減曲線。在音量接近 100% 時，採用雙曲正切或平滑飽和函數限制波峰，防止爆音削波。
    2. 音量調整時即時生效，啟動 1 秒防抖後寫回 `sys_config_t.system_volume`（NVS 單一真相，預設 70%）；不得另建 `"audio"` NVS 分區形成雙來源。現有 audio 預設 80% 須統一。
  - **驗收標準**：滿幅正弦波在 100% 音量下播放無破音；重啟音量保持。

- [ ] **T-03-03：實作 50ms 語音即時打斷機制（Barge-in）與 DMA FIFO 清空**
  - **依賴項目**：`T-03-01`
  - **目標檔案**：修改 `components/audio_engine/audio_engine.c`
  - **函式簽章**：
    ```c
    void audio_engine_trigger_barge_in(void);
    ```
  - **具體做法**：
    1. 當檢測到喚醒詞或短按實體按鍵時，設定原子打斷旗標 `s_barge_in_flag = true`。
    2. 調用 `i2s_channel_disable(tx_chan)` 並立刻清空 DMA FIFO 緩衝，重置播放狀態。
    3. 整個打斷流程耗時嚴格控制在 $< 50\text{ms}$ 內。
  - **驗收標準**：小智長篇播音時，按下按鍵或喊喚醒詞可在 50ms 內瞬間安靜。

- [ ] **T-03-04：實作 PSRAM 500ms 循環滾動預錄緩衝區（Pre-roll RingBuffer）**
  - **依賴項目**：`T-03-01`
  - **目標檔案**：
    - 新增 `components/audio_engine/audio_preroll.c`（$\le 180$ 行）
    - 修改 `components/audio_engine/CMakeLists.txt`
  - **函式簽章**：
    ```c
    esp_err_t audio_preroll_init(uint32_t duration_ms);
    void      audio_preroll_push(const int16_t *samples, size_t count);
    size_t    audio_preroll_extract(int16_t *out_buf, size_t max_count);
    ```
  - **具體做法**：
    1. 在 Octal PSRAM 分配 500ms（16kHz Mono 16-bit = 16,000 Bytes）環形緩衝區。
    2. 待機時持續將麥克風單聲道音訊推入緩衝區，舊資料自動覆蓋。
    3. 喚醒觸發時，一次性將 500ms 音訊導出並拼接在語音辨識流最前段。
  - **驗收標準**：開口第一個字（如「你好」的「你」）100% 完整捕捉不吞字。

- [ ] **G-07：TTS PSRAM 直接播放路徑**
  - **理由／背景**：盤點顯示 TTS 已接收到 PSRAM，但播放仍強制寫 `/sdcard/cache/reply.*`，無 SD 直接回錯誤，與 T-06-05 無 SD 對話驗收直接衝突。這是銜接缺口，不是可延後優化。
  - **依賴項目**：T-03-01、T-03-03、G-06A（voice content type 定義）。
  - **目標檔案**：`main/app_media_voice.c`（盤點 318 行，修改前依 G-11 拆分）、`components/net_manager/voice_cloud.c`（313 行，修改前拆分）、`components/audio_engine/` 播放介面。
  - **具體做法**：
    1. 定義 MP3／WAV in-memory decode 介面、PSRAM buffer ownership 與釋放時機；SD cache 只能是可選路徑，不得是播放必要條件。
    2. 定義 abort／barge-in、播放中新 TTS 到達、256KB 上限與截斷錯誤、content type 不符時的行為；不得再固定假設 `audio/mpeg`。
    3. TTS 播放完成後發出 finished 事件供 T-03-05 進入 5 秒 listening window。
  - **邊界處理**：無 SD、SD 拔除、解碼失敗、buffer 洩漏、連續多輪對話、警示音與 TTS 優先序（見 G-08）須明確。
  - **驗收標準**：拔除 SD 後雲端問答可播放；barge-in 可停止；連續多輪無 PSRAM 洩漏；錯誤 content type 不誤播；編譯、Unity 與硬體實測分別記錄，未實測不得宣稱通過。

- [ ] **T-03-05：實作小智多輪對話 5 秒動態等待視窗與超時狀態機 (`voice_chat.c`)**
  - **依賴項目**：`T-03-04`, `T-03-03`, `G-07`（TTS finished 事件來源）
  - **目標檔案**：
    - 新增/修改 `components/audio_engine/voice_chat.c`（$\le 260$ 行）
  - **函式簽章**：
    ```c
    void voice_chat_on_tts_finished(void);
    void voice_chat_tick_100ms(void);
    ```
  - **具體做法**：
    1. 揚聲器播音結束時，將狀態切換為 `CHAT_STATE_LISTENING_WINDOW`，啟動 5 秒倒數。
    2. 進入該視窗時，將 VAD 能量閾值動態提高 20%（防止環境雜音誤觸發）。
    3. 若 5 秒內有語音輸入，直接進入辨識（無需再次喊喚醒詞）；若 5 秒倒數歸零，靜默切回 `IDLE` 待機。
  - **驗收標準**：5 秒內可流暢追問；無人講話時安靜退回待機，無噪音自激。

- [ ] **T-03-06：實作本地獨立錄音模組（DMA 分塊直寫 SD 卡 WAV）(`local_recorder.c`)**
  - **依賴項目**：`T-02-05`, `T-03-01`
  - **目標檔案**：
    - 新增 `components/audio_engine/include/local_recorder.h`（$\le 80$ 行）
    - 新增 `components/audio_engine/local_recorder.c`（$\le 250$ 行）
  - **函式簽章**：
    ```c
    esp_err_t local_recorder_start(void);
    esp_err_t local_recorder_stop(void);
    bool      local_recorder_is_running(void);
    ```
  - **具體做法**：
    1. 支援離線指令「開始錄音」啟動。
    2. 自動建立固定路徑 `/sdcard/rec/YYYYMMDD_HHMMSS.wav`（不開放路徑／格式設定），先寫入 44B 虛擬 WAV Header；同秒重名時以序號避碰撞，不得覆寫既有錄音。
    3. 以 4,096 Bytes 為一塊，透過 PSRAM 中繼緩衝串流寫入 SD 卡，Core 1 負載 $< 3\%$。
    4. 支援離線指令「停止錄音」，回寫真實檔案長度並安全關閉檔案；達 `record_max_minutes` 或 SD 空間不足時自動停止並安全存檔。
  - **驗收標準**：連續錄音 10 分鐘，檔案正常播放無跳幀破音；OLED 顯示閃爍 `REC` 圖示。

- [ ] **T-03-07：Phase 3 音訊管線、錄音與打斷單元測試**
  - **依賴項目**：`T-03-01` ~ `T-03-06`
  - **目標檔案**：新增 `components/audio_engine/test/test_audio_engine.c`（$\le 200$ 行）
  - **具體做法**：
    1. 驗證 Barge-in 打斷後 50ms 內 DMA 暫停。
    2. 驗證預錄緩衝寫滿 500ms 後覆寫與提取長度精確無誤。
    3. 驗證獨立錄音 WAV Header、錄音上限／SD 空間不足安全存檔、無 SD 時 TTS PSRAM 播放（G-07）與 5 秒 listening window。
  - **驗收標準**：單元測試 100% 通過。

---

## Phase 4：OLED 128x64 全新三段視覺與純指令調光

- [ ] **T-04-01：自建緊湊字模庫：16x24 數字與冒號 (`ssd1306_fonts.c`)**
  - **依賴項目**：無（可平行開發）
  - **目標檔案**：
    - 修改 `components/oled_ui/ssd1306_fonts.c`（第 1 部分，$\le 150$ 行）
    - 修改 `components/oled_ui/include/ssd1306_fonts.h`
  - **函式簽章**：
    ```c
    extern const uint8_t font_16x24_digits[11][48]; // 0~9 與 ':'
    ```
  - **具體做法**：
    1. 製作緊湊 16x24 點陣數字字模（每個字符佔用 $16 \times 24 / 8 = 48\text{ Bytes}$）。
    2. 提供字元繪製介面：`void ssd1306_draw_char_16x24(uint8_t x, uint8_t y, char c);`。
  - **驗收標準**：中央時鐘字體飽滿清晰，無鋸齒毛邊，佔用 Flash 僅約 528 Bytes。

- [ ] **T-04-02：設計與實作小智五態動態圖示（雙訊框 16x16 點陣）**
  - **依賴項目**：`T-04-01`
  - **目標檔案**：修改 `components/oled_ui/ssd1306_fonts.c`（第 2 部分）
  - **函式簽章**：
    ```c
    typedef enum {
        XIAOZHI_ICON_IDLE = 0,
        XIAOZHI_ICON_LISTENING,
        XIAOZHI_ICON_THINKING,
        XIAOZHI_ICON_SPEAKING,
        XIAOZHI_ICON_RECORDING
    } xiaozhi_icon_t;

    void ssd1306_draw_xiaozhi_icon(uint8_t x, uint8_t y, xiaozhi_icon_t icon, uint8_t frame);
    ```
  - **具體做法**：
    1. 為五態各繪製 2 幀 16x16 點陣圖（待機微標、聆聽波形、思考光點、說話聲波、錄音實心圓）。
    2. 提供以每 500ms 切換 `frame = 0` / `1` 的動畫介面。
  - **驗收標準**：動畫切換平滑，生動反應目前小智語音狀態。

- [ ] **T-04-03：實作純軟體 I2C `0x81` 對比度三級平滑自動調光 (`oled_dimmer.c`)**
  - **依賴項目**：`T-00-04`
  - **目標檔案**：
    - 新增 `components/oled_ui/oled_dimmer.c`（$\le 160$ 行）
    - 修改 `components/oled_ui/include/oled_ui.h`
  - **函式簽章**：
    ```c
    void oled_dimmer_update_lux(uint32_t lux);
    ```
  - **具體做法**：
    1. 接收 GY-30 光照度（lux），依三級區間計算目標對比度：
       - `< 20 lux`（暗室）：對比度 `0x10`。
       - `20 ~ 300 lux`（室內）：對比度 `0x7F`。
       - `> 300 lux`（強光）：對比度 `0xFF`。
    2. 引入 3 秒遲滯濾波器（Hysteresis），避免周遭微小光影變化導致頻繁下發 I2C 指令。
    3. 發送 SSD1306 原生指令 `0x81, contrast_val`。
  - **驗收標準**：光線變化時螢幕亮度平滑調節，無可見頻閃或畫面撕裂。

- [ ] **T-04-04：實作 OLED 頂部狀態列渲染（雙軌連線與 !90% 警告）**
  - **依賴項目**：`T-04-01`, `T-02-02`, `G-08`（SGP41 警告圖示與 sync pending 來源）
  - **目標檔案**：修改 `components/oled_ui/oled_ui.c`（第 1 區塊）
  - **具體做法**：
    1. 繪製高度 0~12 區域：
       - 左側：`ONLINE` / `OFFLINE`；網頁模式開啟時追加顯示 `[WEB]`。
       - 右側：顯示未同步筆數（如 `Sync:128`，來源須與 G-03／G-05 的未同步判定一致）；EEPROM 達警告門檻時閃爍 `!90%`；SGP41 超標時顯示警告圖示且不受警示音開關影響。
       - 圖示：Wi-Fi 訊號圖標、SD 卡在位圖標。
  - **驗收標準**：頂部資訊緊湊不擁擠，狀態即時反映。

- [ ] **T-04-05：實作 OLED 中央主視覺區渲染（大時鐘與五態表情）**
  - **依賴項目**：`T-04-01`, `T-04-02`
  - **目標檔案**：修改 `components/oled_ui/oled_ui.c`（第 2 區塊）
  - **具體做法**：
    1. 繪製高度 14~44 區域：
       - 調用 `font_16x24_digits` 渲染高辨識度時鐘 `HH:MM:SS`。
       - 右側調用 `ssd1306_draw_xiaozhi_icon` 繪製當下小智表情微動畫。
       - 獨立錄音期間顯示 `REC 02:45` 閃爍圓點與錄音時長。
  - **驗收標準**：中央時鐘每秒整點跳動，表情動畫流暢。

- [ ] **T-04-06：實作 OLED 底部雙頁定時自動輪播渲染器**
  - **依賴項目**：`T-01-05`
  - **目標檔案**：修改 `components/oled_ui/oled_ui.c`（第 3 區塊）
  - **具體做法**：
    1. 繪製高度 46~63 區域：
    2. 實作軟體定時器：每 3~5 秒自動切換顯示頁面（Page 0 / Page 1）：
       - **Page 0**：顯示環境基礎指標 `26.5°C | 55% | 320Lx`。
       - **Page 1**：顯示空氣品質指標 `VOC:120 | NOx:15 [良]`；超標時顯示警告狀態，warmup／感測器失效時顯示明確狀態而非假正常值。
    3. 全面採用顯存局部 Direct Blit，10 FPS 更新率下 CPU 佔用 $< 2\%$。
  - **驗收標準**：底層數據雙頁每 3~5 秒自動交替輪播，空氣品質評級對齊 VOC 指數。

- [ ] **G-08：SGP41 警告狀態機銜接**
  - **理由／背景**：Lin 第 7 題選 B 要做警告，但原 tasks 無完整警告任務；盤點顯示 config、Web、OLED、speaker、sensor hub 均未銜接。只做顯示或只做 Web 欄位都無法落地。
  - **依賴項目**：G-01、T-01-05、T-04-04、T-04-06、T-05-03、G-10。
  - **目標檔案**：`components/sensor_hub/`（警告判定或事件來源）、`components/board_config/include/system_types.h`（欄位見 G-01）、`components/oled_ui/oled_ui.c`、`components/audio_engine/`（警示音）、`components/net_manager/web_config.c`／`index.html`／`app.js`（Web 設定）。
  - **具體做法**：
    1. 預設 VOC 門檻 250、NOx 門檻 100、警示音開啟、冷卻 10 分鐘；Web 可調整門檻、警示音開關與冷卻，validation 範圍見 G-10。
    2. 遲滯固定 10% 並寫入 header／測試：觸發為 `>=` 門檻，解除為 `<=` 門檻的 90%（預設 VOC 250→225、NOx 100→90）；使用者改門檻後解除值自動以 90% 計算。數值降到解除門檻以下才清除警告，避免門檻附近抖動。
    3. OLED 警告超標期間持續顯示，不受警示音開關影響；警示音只在首次超標或冷卻結束後仍超標時播放，冷卻內不重複鳴響。
    4. warmup 期間、SGP41 失效、數值 invalid 時不誤報，並在 OLED／Dashboard 顯示狀態。
    5. 定義警告音與 TTS、本地音樂、錄音、barge-in 的優先序；錄音中或對話中是否延後警示音須明確。
  - **邊界處理**：門檻被設為極端值、冷卻為 0、感測器間歇失效、警告中改設定，行為須明確且不無限鳴響。
  - **驗收標準**：超標顯示警告；門檻附近不抖動；冷卻內不重複鳴響；關閉警示音仍顯示 OLED；warmup／失效不誤報；編譯、Unity 與硬體實測分別記錄。

- [ ] **T-04-07：Phase 4 OLED 顯存合成與圖形渲染單元測試**
  - **依賴項目**：`T-04-01` ~ `T-04-06`
  - **目標檔案**：新增 `components/oled_ui/test/test_oled_ui.c`（$\le 160$ 行）
  - **具體做法**：
    1. 離線顯存緩衝區測試：模擬各狀態組合下渲染顯存，斷言顯存無陣列越界。
    2. 驗證雙頁輪播、三級調光遲滯、Sync／`!90%`／REC／SGP41 警告顯示與顯存越界組合。
  - **驗收標準**：單元測試 100% 通過。

---

## Phase 5：網路安全配網、APSTA 雙模、Web 設定與雲端協定裝置端

- [ ] **G-09：按鍵與 AP 狀態機銜接**
  - **理由／背景**：盤點顯示現有按鍵 1.5 秒立即開加密純 AP，短按切 Wi-Fi；與 Lin 決策及 APSTA、3～10 秒放開、10 秒 factory、首次配網不逾時不一致。按鍵、AP、barge-in 與 factory 必須共用一套狀態機，否則會互相觸發。
  - **依賴項目**：T-03-03、T-05-01、T-05-02、T-06-02、G-11。
  - **目標檔案**：`components/net_manager/net_mode_ctrl.c`、`main/button_controller.c`（新增，見 T-06-02）、`main/main.c`（boot 手勢分離）。
  - **具體做法**：
    1. 短按放開判定；播音中優先 barge-in，待機才切換 Wi-Fi；1.5～3 秒無效；3～10 秒放開切換 Web；滿 10 秒直接 factory，不先切 Web；長按觸發後放開不誤觸短按。
    2. boot 按住進 Unity menu 與日常手勢分離，判定時間與 release guard 明確定義。
    3. AP 首次配網不逾時、日常 5 分鐘無實際操作關閉、Dashboard 輪詢不重置、儲存成功立即關閉、APSTA 不中斷 STA／雲端。
  - **邊界處理**：按鍵抖動、開機按住不放、factory 中斷電、AP 開啟時 STA 斷線、儲存失敗時是否保持 AP，行為須明確。
  - **驗收標準**：各手勢邊界時間正確；日常 AP 逾時關閉；首次配網不逾時；開 AP 時 STA／雲端不中斷；編譯、Unity 與硬體實測分別記錄。

- [ ] **T-05-01：實作免密碼開放熱點 `Xiaozhi-Setup` 與 APSTA 雙模共存 (`net_mode_ctrl.c`)**
  - **依賴項目**：`T-00-03`
  - **目標檔案**：
    - 修改 `components/net_manager/net_mode_ctrl.c`（$\le 260$ 行）
    - 修改 `components/net_manager/include/net_manager.h`
  - **函式簽章**：
    ```c
    esp_err_t net_mode_enter_ap_setup(void);
    esp_err_t net_mode_exit_ap_setup(void);
    bool      net_mode_is_ap_setup_active(void);
    ```
  - **具體做法**：
    1. 開啟 SoftAP 名稱固定為 `Xiaozhi-Setup`，設定為開放無密碼（`WIFI_AUTH_OPEN`）。
    2. 配置 Wi-Fi 模式為 `WIFI_MODE_APSTA`：若 STA 原本已連線，開啟熱點期間不中斷 STA 對外網路與雲端串流。
  - **驗收標準**：手機搜尋無密碼直接連入 `192.168.4.1`，STA 網路同時保持暢通。

- [ ] **T-05-02：實作 SoftAP 安全防護機制（5 分鐘超時自動休眠）(`net_mode_ctrl.c`)**
  - **依賴項目**：`T-05-01`
  - **目標檔案**：修改 `components/net_manager/net_mode_ctrl.c`
  - **具體做法**：
    1. 區分首次配網／原廠復原後（不逾時）與日常手動開啟（5 分鐘無實際操作逾時）。
    2. 只有使用者實際操作才重置計時器，Dashboard 背景輪詢不重置；日常模式逾時自動呼叫 `net_mode_exit_ap_setup()`，APSTA 下只關 AP／Web、保留 STA。
    3. 網頁端點擊「儲存配置」並套用成功後，立即自動關閉熱點。
  - **驗收標準**：日常開啟後發呆 5 分鐘熱點自動消失；首次配網不逾時；Dashboard 開著輪詢不無限延長；點擊儲存成功後熱點立即關閉且 STA 不中斷。

- [ ] **T-05-03：擴展 Web 表單支援系統配置參數與 NVS 持久化 (`web_config.c`)**
  - **依賴項目**：`T-00-03`, `T-05-01`, `G-01`, `G-06A`, `G-10`
  - **目標檔案**：修改 `components/net_manager/web_config.c`（$\le 280$ 行）
  - **具體做法**：
    1. 實作 `/save` POST 解析本版欄位：Wi-Fi、API Base URL、Token、cloud 開關、NTP、SHT41／GY-30 間隔、SGP41 唯讀 1 秒、歸檔週期、EEPROM 警告門檻、SD 留存策略、音量、錄音上限、VOC／NOx 警戒、警示音開關與冷卻；實際欄位數以列舉為準，不硬湊 17 項。
    2. 後端校驗所有欄位；SGP41 interval 竄改也強制 1 秒；Base URL 只接受 G-06A 支援的 scheme；提供測試連線。
    3. 更新 RAM 配置並寫入 NVS Flash，更新 CRC32。
  - **驗收標準**：本版列舉欄位重開機後完整還原；SGP41 readonly 後端強制有效；Base URL 更換後感測與語音端點同步切換；表單儲存無記憶體洩漏。

- [ ] **T-05-04：實作 Web 端敏感資訊安全遮罩（Wi-Fi 密碼與 Token 遮罩）**
  - **依賴項目**：`T-05-03`
  - **目標檔案**：修改 `components/net_manager/web_config.c`
  - **具體做法**：
    1. 前端請求 `/config` 時後端不得回傳 Wi-Fi 密碼與 Token 明文；以遮罩或 has_pass／has_token 旗標表示已設定，UI 語意須單一明確。
    2. 提交表單時遮罩值或留空代表不修改；只有輸入新值才覆寫；清除 Token 須有明確操作。
  - **驗收標準**：他人連入熱點無法透過原始碼窺探真實 Wi-Fi 密碼與小智 Token。

- [ ] **T-05-05：升級 Web Dashboard 即時數據 API (`web_dashboard.c`)**
  - **依賴項目**：`T-01-05`, `T-05-01`
  - **目標檔案**：
    - 新增 `components/net_manager/web_dashboard.c`（$\le 240$ 行）
    - 修改 `components/net_manager/CMakeLists.txt`
  - **函式簽章**：
    ```c
    esp_err_t register_web_dashboard_routes(httpd_handle_t server);
    ```
  - **具體做法**：
    1. 註冊 `/api/status` GET 路由，輸出 JSON：
       `{"temp":26.5,"humi":55.0,"lux":320,"voc":120,"nox":15,"sgp41_warn":false,"ip":"192.168.1.100","rssi":-62,"eeprom_pct":15,"eeprom_count":154,"sd_free_mb":14200,"sync_pending":0}`。欄位來源見 G-10；感測器 warmup／失效時須回傳狀態，不得以假正常值填充。
    2. 內嵌輕量化 HTML/CSS/JS 儀表板，手機瀏覽器每 2 秒輪詢更新。
  - **驗收標準**：手機即時查看儀表板，SGP41 VOC/NOx 與環境指標即時跳動顯示。

- [ ] **G-10：Web 設定後端強制規則與 Dashboard 資料來源**
  - **理由／背景**：SGP41 readonly 不能只靠前端；Dashboard 需要 live cache、IP、RSSI、sync pending 等單一資料來源；盤點另發現 Web 允許 ws／wss，但上傳／語音只接受 http／https，設定成功不代表可用。
  - **依賴項目**：G-01、T-01-05、T-05-03～T-05-05、G-06A、G-08。
  - **目標檔案**：`components/net_manager/web_config.c`、`web_api.c`（盤點 304 行，修改前依 G-11 拆分）、`web_dashboard.c`（新增）、`index.html`、`app.js`。
  - **具體做法**：
    1. 後端強制 SGP41 interval=1，validation 所有新欄位（含 VOC／NOx 門檻、警示音開關、冷卻、Base URL、Token 長度）。
    2. Token／password 不回明文；save 後 AP 行為與 T-05-02 一致。
    3. Dashboard JSON 欄位逐一定義來源：live cache、net IP／RSSI、EEPROM count／pct、SD free、sync pending、SGP41 warn／warmup／invalid 狀態。
    4. Dashboard 輪詢不重置 AP timeout；不支援的 URL scheme 在儲存時明確拒絕，或完整支援後才允許。
    5. 測試連線只驗證 Base URL／Token／協定可用性，不刪除或標記任何未同步資料。
  - **邊界處理**：竄改表單、超長欄位、非法數值、感測器未就緒、STA 未連線時 Dashboard 行為須明確。
  - **驗收標準**：竄改表單不能改 SGP41 週期；Dashboard VOC／NOx 即時更新；敏感欄位不外洩；非法 URL 明確拒絕；編譯與 Unity 實跑通過。


- [ ] **G-06A：雲端協定與裝置端 ACK／冪等重傳（先定協定，後端之後再做）**
  - **理由／背景**：Lin 已核准先定簡單協定、裝置端先做，後端 MVP 之後再補且不阻擋裝置開發。盤點現況只有 HTTP 2xx 整批成功，無 Token、device／batch／seq range、accepted ACK 或冪等鍵；`server_url` 語意也不一致（感測直接 POST 到 URL 本身、語音 POST 到 `{server_url}/voice/chat`）。
  - **依賴項目**：G-01、G-02、G-05、T-05-03、T-06-01。
  - **目標檔案**：`components/net_manager/sync_engine.c`、`components/net_manager/net_manager.c`、`components/net_manager/voice_cloud.c`、`components/net_manager/web_config.c`／`index.html`／`app.js`（Base URL、Token、測試連線）、`main/app_storage_sync.c`。
  - **協定定義（裝置端施工基準）**：
    1. `server_url` 為 API Base URL，Web 可更換並存 NVS；感測端點固定 `POST {server_url}/v1/records/batch`，語音端點固定 `POST {server_url}/v1/voice/chat`。Base URL 結尾斜線正規化規則須寫入程式與測試。
    2. 感測批次帶 `Authorization: Bearer <token>` 與 `X-Device-Id: xiaozhi-<12 位小寫 hex eFuse MAC>`；body 固定 JSON v1，含 `schema_version`、`device_id`、`batch_id`、`seq_epoch`、`seq_from`、`seq_to`、`record_count`、`records[]`（每筆含 `seq_id`、`timestamp`、`temperature_c`、`humidity_rh`、`lux`、`voc_index`、`nox_index`、`peak_voc`、`status_flags`），每批最多 50 筆；送出前驗證本地 record CRC32，不另加自訂批次 CRC，正式環境使用 HTTPS。`batch_id` 格式為 `<device_id>-<seq_epoch>-<seq_from>-<seq_to>`。
    3. 後端 ACK 回 `accepted_from`、`accepted_to`、`accepted_count`；裝置只刪除／標記／推進 ACK 範圍，partial ACK 只推進已接受部分。
    4. ACK 遺失、連線中斷、重開機後重傳同一批不得改 seq；後端以 `(device_id, seq_epoch, seq_id)` 唯一限制去重（後端實作見 G-06B）。
    5. Token 錯誤、URL 空、cloud 關閉、伺服器未部署時：不上傳、不刪資料、保留離線紀錄並明確顯示狀態；retry 採 backoff，不得無限高速重試。
    6. Web「測試連線」只驗證 Base URL／Token／協定版本，不上傳或標記感測資料。
    7. 語音端點帶 Token 與音訊格式 headers；錯誤格式、TTS content type 與 G-07 一致。
  - **邊界處理**：seq 跨 65535、partial ACK 範圍不連續、ACK 欄位缺失／格式錯誤、伺服器只回 2xx 無 ACK body 時，一律視為未確認並保留資料，不得猜測成功。
  - **驗收標準**：以 mock server 驗證完整 ACK、partial ACK、ACK 遺失重傳、Token 錯誤、URL 空／cloud 關閉不刪資料；Base URL 更換後兩端點同步切換；編譯與 Unity 實跑通過。真實後端驗收屬 G-06B，未完成前不得宣稱雲端已打通。

- [ ] **T-05-06：Phase 5 網路狀態機、安全超時與 Web API 單元測試**
  - **依賴項目**：`T-05-01` ~ `T-05-05`
  - **目標檔案**：新增 `components/net_manager/test/test_net_manager.c`（$\le 180$ 行）
  - **具體做法**：
    1. 測試首次配網不逾時、日常 5 分鐘逾時、Dashboard 輪詢不重置、儲存成功關閉。
    2. 測試密碼／Token 遮罩不覆寫、SGP41 readonly 後端強制、Base URL validation／測試連線、警告欄位 validation；舊 1.5 秒 AP 測試預期須重寫。
  - **驗收標準**：單元測試 100% 通過。

---

## Phase 6：斷網最舊優先補傳排空狀態機與整機聯調

- [ ] **T-06-01：實作最舊優先（FIFO）三階段雲端排空補傳狀態機 (`sync_pipeline.c`)**
  - **依賴項目**：`T-02-01`, `T-02-06`, `T-05-01`, `G-03`, `G-04`, `G-05`, `G-06A`
  - **目標檔案**：
    - 新增 `components/net_manager/sync_pipeline.c`（$\le 280$ 行）
    - 修改 `components/net_manager/CMakeLists.txt`
  - **函式簽章**：
    ```c
    void sync_pipeline_trigger(void);
    bool sync_pipeline_is_busy(void);
    ```
  - **具體做法**：
    1. 當 Wi-Fi 連線恢復且雲端連線開啟時啟動排空任務，**暫時鎖定 PSRAM 即時上傳**。
    2. **第 1 階段（SD 卡排空）**：掃描 SD 最舊未同步 `.bin`，按 seq／時間依 G-06A 逐批上傳；只依 ACK 範圍推進，整檔 ACK 完成後才改名 `.synced`（同日序號）或刪除。
    3. **第 2 階段（EEPROM 排空）**：SD 卡日誌上傳完畢後，讀取 EEPROM 未同步紀錄逐批上傳；只依 ACK 範圍更新 synced watermark，不得以指針歸零代替 watermark。
    4. **第 3 階段（PSRAM 恢復）**：歷史積壓資料全部確認歸零後，解除鎖定，恢復 PSRAM 最新數據即時直傳。
  - **驗收標準**：斷網紀錄恢復連網後依 seq／時間順序上傳；partial ACK、ACK 遺失重傳、重開機後續傳均不遺失、不重複標記；未 ACK 資料保留。真實後端去重驗收屬 G-06B。

- [ ] **T-06-02：整合實體按鍵 (GPIO 1) 四重手勢控制器 (`button_controller.c`)**
  - **依賴項目**：`T-00-04`, `T-03-03`, `T-05-01`
  - **目標檔案**：
    - 新增 `main/button_controller.c`（$\le 220$ 行）
    - 新增 `main/include/button_controller.h`
  - **具體做法**：
    1. 實作 50ms 軟體消抖，區分四重手勢：
       - **開機按住 $> 300\text{ms}$**：分流進入 Unity 單元測試選單（`unity_run_menu()`）。
       - **運行時短按（$< 1.5\text{s}$）**：若揚聲器正在播放，優先執行語音打斷（Barge-in）；待機狀態下切換 Wi-Fi 連線模式。
       - **1.5～3 秒放開**：無效操作。**運行時長按 3～10 秒後放開**：開啟或關閉 `Xiaozhi-Setup` 網頁模式。
       - **按住滿 10 秒**：直接執行原廠復原，不先切換 Web；抹除 NVS 設定並自動重啟，復原後首次配網 AP 不逾時。
  - **驗收標準**：按鍵手勢判定精準，長按觸發後釋放不誤觸短按。

- [ ] **T-06-03：整合 NTP 網路校時與 DS3231 RTC 走時回寫校準 (`time_sync.c`)**
  - **依賴項目**：`T-00-03`
  - **目標檔案**：
    - 新增 `components/board_bsp/time_sync.c`（$\le 160$ 行）
    - 修改 `components/board_bsp/include/board_bsp.h`
  - **具體做法**：
    1. 連上 Wi-Fi 後自動啟動 SNTP，伺服器依設定值（預設 `time.stdtime.gov.tw`，備援 `pool.ntp.org`）；不得再寫死舊伺服器而忽略 Web 設定。
    2. 校時成功後獲取當前 UNIX 時間戳，將最新時間回寫修正 I2C DS3231 RTC 晶片。
    3. 設定系統時區為 `UTC+8`。
  - **驗收標準**：連網後 5 秒內完成校時並回寫 DS3231；拔掉電源後 DS3231 持續由鈕扣電池精確走時。

- [ ] **T-06-04：系統全模組組裝與主任務入口 (`main/main.c`)**
  - **依賴項目**：Phase 0 ～ Phase 6 所有模組
  - **目標檔案**：修改 `main/main.c`（$\le 250$ 行）
  - **具體做法**：
    1. `app_main()` 依序初始化硬體與服務：
       NVS／設定（G-01）→ board → EEPROM／SD 掃描與 seq 接續（G-02／G-03）→ sensor hub（Core 0）→ audio（Core 1）→ OLED → net／Web／sync；單點故障隔離降級，過時註解依 G-12 更正。
    2. 開機瞬間檢查 GPIO 1 電平：若按住 $> 300\text{ms}$ 則直接引導進入 Unity 測試菜單，否則進入正常業務迴圈。
  - **驗收標準**：編譯零錯誤，系統平穩啟動，無 Watchdog 觸發。

- [ ] **G-06B：後端 MVP（接收、驗 Token、入庫、ACK；不阻擋裝置開發）**
  - **理由／背景**：Lin 後端尚未做好，且擔心 ACK／Token 讓後端複雜化。已核准拆分：G-06A 先定簡單協定與裝置端，後端之後以最小版本接上；語音 AI、儀表板、帳號與多裝置管理後續擴充，不在本任務範圍。
  - **依賴項目**：G-06A 協定定案；不阻擋 Phase 1～5 裝置開發與 mock server 驗證。
  - **目標檔案**：後端 repo／目錄待 Lin 指定；本文件不鎖定後端技術棧、部署方式或資料庫，只定義 API 契約與驗收。G-06B 施工前再選型，預設建議 Python FastAPI＋SQLite（單機／家庭 MVP），正式多使用者再評估 PostgreSQL。
  - **具體做法**：
    1. 實作 `POST /v1/records/batch`：驗 Token、解析 JSON v1 的 device／batch／seq epoch／seq range／count／records、驗證欄位與範圍、寫入資料庫、回 `accepted_from`／`accepted_to`／`accepted_count`。
    2. 資料庫以 `(device_id, seq_epoch, seq_id)` 唯一限制去重；重傳同一批回相同 ACK 語意，不產生重複紀錄。
    3. Token 錯誤、格式錯誤、seq 範圍與 count 不一致回明確錯誤且不入庫；partial 成功時 ACK 只涵蓋已入庫範圍。
    4. `POST /v1/voice/chat` 的語音 AI／TTS 與 Web 儀表板列為後續擴充；MVP 若先提供 stub，須明確回未實作錯誤，不得假裝成功。
  - **邊界處理**：seq 跨 65535、重複批次、批次範圍不連續、伺服器重啟、資料庫寫入部分失敗，行為須與 G-06A 一致。
  - **驗收標準**：裝置以 Web 更換 Base URL 後可連到後端；完整 ACK、partial ACK、ACK 遺失重傳去重、Token 錯誤不入庫均實測通過。後端未完成前，本項保持未勾選。

- [ ] **T-06-05：全系統整合壓力驗收與長效穩定性測試**
  - **依賴項目**：`T-06-04`
  - **目標檔案**：專案全系統驗收
  - **具體驗收步驟**：
    1. **拔插電源測試**：系統連續運行中隨機拔除 USB 電源 5 次，重新上電後驗證開機二分搜尋能瞬間定位端點，歷史日誌無損，RTC 走時精準。
    2. **無 SD 卡對話測試**：拔除 SD 卡，向小智提問，驗證雲端 AI 語音回覆在 PSRAM 中正常流轉播放，喇叭播報完全正常。
    3. **長效運行測試**：連續運行 2 小時，驗證 SGP41 1s 採樣、OLED 10 FPS 渲染、Wi-Fi 傳輸並存時，SRAM 最小剩餘 $> 2\text{KB}$，PSRAM 無洩漏。
  - **驗收標準**：上述項目實際執行並記錄結果後才可勾選；未編譯、未跑 Unity、未上硬體、後端未完成時，不得宣稱全項通過或具備量產基準。

- [ ] **G-12：文件與程式不一致更正清單（隨任務同步、Phase 6 收尾確認）**
  - **理由／背景**：盤點發現多處文件／程式差異，若不寫入新版 tasks，未來開發者會重複誤判或把舊行為改回來。
  - **依賴項目**：G-01～G-11 定案後同步修訂；Phase 6 收尾前確認。
  - **目標檔案**：本 `tasks.md`、相關 header 註解、`main/main.c` 過時註解、Web UI 文字。
  - **具體做法**：逐項更正並記錄：SGP41 conditioning／measure command、Gas Index 來源與輸出範圍、密碼／Token 遮罩語意、I2S RX 格式、sensor hub Core 0、EEPROM 1024 筆、SD 單一目錄／格式、TTS 無 SD 路徑、SGP41 警告預設、Base URL 端點、音量單一真相與預設 70%。舊規格的 2040 筆、TTS 存 SD、線性調光、MP3 錄音等已排除敘述不得再被引用為施工依據。
  - **邊界處理**：更正文件時不得把未實測事項寫成已通過；未驗證事項保留「待驗證」標記；已定案事項不得再寫成待決定。
  - **驗收標準**：新版 tasks 每項任務的檔案、函式、邊界、驗收與程式現況不再互相矛盾；文件修訂經 Lin 核准後才寫入 repo。


## 待驗證事項

- Token 長度、Device ID 來源、Authorization 格式、JSON v1 批次格式、SD raw records 格式、synced watermark、SGP41 10% 遲滯、SD purge 門檻均已於 2026-12-11 定案，見決策紀錄與對應任務，不得再列為待決定。
- 後端已依預設選型實作 G-06B MVP（FastAPI＋SQLite，`backend/`，pytest 通過）；部署方式與真實裝置連線待 Lin 決定與實測。語音 AI（`/v1/voice/chat` 目前明確 501 stub）／儀表板屬後續擴充。
- 編譯、Unity、硬體、斷電、SD 熱插拔、長效運行與真實後端驗收均待實際執行；完成前不得勾選對應驗收或宣稱通過。
