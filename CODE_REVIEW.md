# xiaozhi_iot 全專案獨立程式碼審查報告

日期：2026-12-12。基準 GitHub `041389d`（本地 `07bebb5`）；審查 10 項修復後 HEAD `dbce5c8`，其後 Lin 核准補修 3 項，現本地 HEAD `51295b0`（未 push，推送核准逾時，待重推 54 檔）。本檔為本地報告，不在推送清單內。

## 結論（先講答案）

**修復前：不能說能正確運行。** 編譯與測試全過，但邏輯審查找到 3 個阻斷級 bug（EEPROM callback 死鎖必現、seq 重開機重用靜默丟資料、seq gap 毒批次永久卡死補傳），上機第一次觸發儲存警告/flush 就會掛。
**修復後：10 項明確 bug 已修、build 0 warning、host stress PASS、backend pytest 25 passed。** 規格符合度：符合 7、待硬體驗證 45、部分 6、不符合 0（58 項；矩陣見下半部，auto_dimming 部分已修）。是否「滿足規格」：軟體面滿足，硬體驗收（Unity 上機、斷電、感測、2 小時長效、真後端）未做前不能宣稱整體通過。原另有 3 項需 Lin 決策（Web 無認證、AP 狀態鎖、audio busy 狀態機），已依 Lin 核准全數修完（`b74213d`／`51295b0`／`5fe3652`），見下方追記。

## 已驗證
- Clean build esp32s3：exit 0、0 compiler warning、bin 0x20bbe0、app 49% free（修復後）
- Host stress PASS（200天歸檔、10萬筆補傳去重、preroll、recorder、SGP41 7天）
- Backend pytest 25 passed（修復後，新增4）
- gcc -fanalyzer 全94檔、TODO/FIXME 0、重複定義0、自寫檔>300行 0（dr_mp3.h除外）
- Unity 107+ 案例編入韌體，未上機

## 阻斷級（已修）
1. **EEPROM callback 持鎖重入死鎖**：warn/flush cb 內 refresh→get_unsynced_count 對非遞迴 mutex 再取鎖。觸發：跨90%警告、寫滿、任何flush（含開機）。修：`27270a6` 解鎖後派發。
2. **Live seq 未持久化**：長期在線重開機 seq 重用，後端去重假ACK靜默丟新資料。修：`b3eb517` NVS high-water 128筆區塊預留。
3. **seq gap 毒批次**：segment 不切 gap，後端整批422永久卡死。修：`a56e633` gap/重複截斷+超範圍null+drain無進展守衛。

## 重要（已修）
- main watermark 第二套解析遺失epoch/CRC → 改 eeprom_bb_get_watermark（27270a6）
- config RMW 競態 RAM/NVS不一致 → 全程上鎖（6b7a615）
- voice PCM 指標共用被下一段覆寫 → submit複製PSRAM（cf36745）
- sd wav/mp3 鎖逾時跳過fclose leak×10 → cf36745
- backend payload衝突假ACK/body無上限/commit殘留/token hash格式 → e3a7acc（409/413/rollback/fail-fast）
- OLED auto_dimming未接/時鐘不走秒/!AIR被遮蔽/lux無效覆寫 → dbce5c8
- SGP41 cooldown=0永不再響/beep先消費 → dbce5c8

## 重要（原未修，需決策/重構；已修，見追記）
1. **Web全端點無認證**（web_config.c/web_api.c，LAN常駐）：遮罩防讀不防改，AP/LAN內可改Wi-Fi/Token/server_url。選項：Basic Auth/PIN/僅AP可改/接受區網信任。產品決策未擅自加。
2. **audio busy狀態機脫節**：音樂播畢不清除、TTS finished generation混淆、警示音借TTS路徑誤開listening window且可打斷TTS。需單一狀態機+ generation。
3. **AP session狀態無鎖**跨task torn read；Wi-Fi transition錯誤被吞不重試；fallback AP被當日常AP 5分鐘關閉。
4. 其他中級：barge-in放開才判定與50ms預算矛盾、TX pending無generation、stop flag可被清除、TTS截斷當completed、voice abort無generation、sync trigger繞backoff、儲存不可用仍解鎖live且無remount重試、SD ack offset未綁檔案身分、legacy merge無界malloc、lazy mutex競態。詳見各審查子報告摘要（本檔下半矩陣+AUDIT_FIX_REPORT.md）。

## 次要
死API/未用函式12個、board_bsp CMake多餘include、main.c sign-compare、sync_engine.c GitHub殘留（本地已刪、未編譯）、psram_window_hours無消費者、sync_pending不含SD待上傳、T-02-03全掃描 vs 規格二分搜尋文字偏離、DMA無顯式MALLOC_CAP_DMA證據。

## 需硬體才能驗證
Unity上機、I2S/barge-in延遲、感測實值、EEPROM斷電、SD實卡、APSTA手機連線、按鍵factory、2小時長效、真後端HTTPS往返。

---
# xiaozhi_iot 規格符合度矩陣（唯讀盤點）

- 基準：`~/workspace/xiaozhi_iot_work` HEAD `07bebb5`（ESP32-S3-N16R8 鎖定），對照 `Specification/tasks.md`（920 行，58 項）＋決策紀錄 12 條。
- 方法：逐項讀程式碼找證據（檔案:行）、Unity 案例盤點（共 107 個 TEST_CASE，編入韌體未上機）、實跑 host 壓力測試與 backend pytest。未改 repo（`git status` 乾淨）。
- 本次實跑證據：`host_tests/run_stress.sh` → STRESS PASS（200 天歸檔、10 萬筆補傳去重、preroll、recorder ring、SGP41 warn 7 天）；`backend` pytest → **21 passed**。`idf.py build` 本次未重跑，沿用 tasks.md:28-48 紀錄（0 warning、bin 0x20B010、app 49% free）。
- 判定定義（依 tasks.md Definition of Done：Unity 須實跑才可勾選）：
  - **符合**：靜態／編譯期／host 實跑即可完全驗證。
  - **待硬體**：實作與 Unity 案例齊全，但驗收需上機（Unity 實跑／感測實測／斷電／長效），尚未執行，不得勾選。
  - **部分**：有實作缺口或與規格文字偏離（功能大致成立）。
  - **不符合**：與規格矛盾且無合理替代。
- **總計：符合 7、待硬體 45、部分 6、不符合 0（共 58）。**

## Phase 0（8 項）

| 任務 | 判定 | 證據（檔案:行／測試） | 備註 |
|---|---|---|---|
| T-00-01 32B record | 符合 | `system_types.h:42-46` 旗標、`:68-73` packed+static_assert 32B、無效值常數 | CRC16 union/DHT22 alias 已移除（`:48` 註記） |
| T-00-02 live cache | 符合 | `system_types.h:130-135` 結構+snapshot 宣告；mutex 逾時回退在 sensor_hub | hub 串接見 T-01-05 |
| T-00-03 sys_config | 符合 | `system_types.h:163-191`（magic/version/CRC 尾 `:224-225` assert）；預設 `system_types.c:59,89-103` | 經 G-01 補齊；另含規格外 `psram_window_hours`（見 G-10 部分） |
| G-01 版本/Token/警告欄位 | 待硬體 | `system_types.h:164` version=2、`:183-187` 警告+sd_warn 欄位、legacy v1 遷移 `:196-242`；`net_config_store.c:144-180` 遷移/重建/舊開關清除；test_phase0_types 5 案 | Token char[128]、預設 250/100/開/10min；重開機還原待上機 |
| T-00-04 腳位宏 | 符合 | `board_config.h:17-37`（BTN1/MIC 4,5,6/SPK 15,16,7/I2C 8,9/SD 10-13；0x44/0x59） | 避開 strapping 0,3,45,46 與 PSRAM 33~37；無 GPIO38 |
| T-00-05 移除 LEDC | 符合 | `board_bsp.c:6,120` 註記；全域 grep 無 LEDC 驅動引用（僅註解） | GPIO1 按鍵保留 |
| T-00-06 Phase0 測試 | 待硬體 | `test_board_bsp.c` 7 案＋`test_phase0_types.c` 5 案，經 `board_bsp/CMakeLists.txt:1` 編入 | Unity 未上機實跑，不得宣稱通過 |
| G-11 拆分 ≤300 行 | 符合 | 自寫 .c/.h 全數 ≤300（最大 voice_cloud.c/cloud_proto_core.h 各 299）；index.html 232、backend .py ≤119 | 第三方 `dr_mp3.h` 5241 行依規格除外；拆分後行為等價待 Unity |

## Phase 1（8 項）

| 任務 | 判定 | 證據 | 備註 |
|---|---|---|---|
| T-01-01 移除 DHT22 | 符合 | 無 dht22 檔案/引用（grep 僅 system_types.h:48 移除註記） | |
| T-01-02 SHT41 驅動 | 待硬體 | `sht41.c:17` 0xFD、`:19` 10ms、`:21-22` CRC8 0x31/0xFF、`:102-103` RH clamp | 連續 50 次成功率待實測 |
| T-01-03 SGP41 raw | 待硬體 | `sgp41.c:20-22` conditioning 0x2612/measure 0x2619/50ms、`:42` 補償換算 | datasheet 流程已區分 |
| T-01-04 Gas Index | 待硬體 | `sgp41_algo.c:5` 明示自製 float adaptive baseline 非官方、`:18` 45s warmup、`:20` 上限 500、輸出 clamp 1..500 | 函式簽章與規格文字不同（algo_process_raw）；RAM<2KB/穩定性待實測 |
| G-02 seq/CRC32 統一 | 待硬體 | `system_types.h:76-107` epoch/watermark/CRC32 API；`main.c:117-163` 開機掃 EEPROM+SD 接續（上限 65536、CRC 失敗跳過）；test_sensor_hub_core 3 案 | 殘留：`board_calc_crc16` 工具函式仍存在（`board_bsp.c:123`）但 record 已不用；重開機接續待上機 |
| T-01-05 sensor_hub 中樞 | 待硬體 | `sensor_hub.c:30,33` tick 1000ms/Core0、`:198-209` 每 tick 固定 sample_sgp41、SHT/GY/log 依設定、`:243-244` 釘 Core0 | SGP41 固定 1 秒不受 Web 影響；鎖定 <1ms 待實測 |
| T-01-06 快照打包 | 待硬體 | `sensor_snapshot.c:144` 峰值原子重置；`sensor_hub.c:180-187` CRC32/seq；test_sensor_hub 7 案 | |
| T-01-07 Phase1 測試 | 待硬體 | test_sensor_hub 7＋test_sensor_hub_core 3 案（1 秒固定、失效標記、seq 接續） | Unity 未實跑 |

## Phase 2（10 項）

| 任務 | 判定 | 證據 | 備註 |
|---|---|---|---|
| G-03 EEPROM 不覆寫狀態機 | 待硬體 | `eeprom_blackbox.c:2-6` 1024 slot 線性、`:157-175` 滿載先轉存仍滿回 NO_MEM 不覆寫、watermark `system_types.h:84-92`；test_phase2_storage 4 案 | 921 警告/1024 不覆寫/斷電定位待上機 |
| T-02-01 32KB 單頁寫入 | 待硬體 | `system_types.h:20` MAX=1024；`eeprom_blackbox.c:185-187` addr=idx*32 不跨頁、read-back verify | 寫入 5~6ms 待實測；config partition 已退場（load/save 回 NOT_SUPPORTED） |
| T-02-02 90% 告警 | 待硬體 | `eeprom_blackbox.c:130-150` 跨門檻警告+嘗試轉存、設定變更即時重評估 | 偏離註記：水位以「未同步筆數」計，非規格文字的 total_records_count；語意上與 G-03 一致 |
| T-02-03 開機二分搜尋 | **部分** | `eeprom_search.c:4-11` 明文不採二分、改有界全掃描 1024 slot（`:141-145` 分塊讀）；test_eeprom_search 2 案 | 功能等價且理由充分（環形旋轉+損壞 slot 使二分前提不成立），但違反規格「迭代 ≤10、開機 <10ms」文字；實際掃描耗時待上機量測，建議修訂 tasks.md 或量測後結案 |
| T-02-04 斷電損壞修復 | 待硬體 | `eeprom_blackbox.c:195-205` 半截寫入標 REPAIR 待覆寫修復；scan 跳過 CRC 損壞 | 人工斷電模擬待硬體 |
| T-02-05 SD 按日歸檔 | 待硬體 | `sd_media_logger.c:139-168` raw 32B append、fsync、read-back 逐筆比對、失敗回滾 | `/sdcard/logs/YYYYMMDD.bin`；無 SD 回錯誤不清空 EEPROM |
| T-02-06 同步處置+purge | 待硬體 | `sd_media_logger.c:55-64` DELETE/KEEP .synced、`:185-230` purge 只刪最舊 .synced；呼叫點 `app_storage_flush.c:41` 帶 cfg.sd_warn_free_mb | 永不刪未同步 .bin/錄音；同日序號避碰撞 |
| G-04 整批轉存交易 | 待硬體 | `eeprom_blackbox.c:42-80` 部分成功推進 watermark 前綴、失敗保留、SD 尾端去重防重複 append | 跨日分組在 flush callback；中途失敗/斷電待上機 |
| G-05 SD 目錄/格式統一 | 待硬體 | `sd_media_logger.h:12,29` 單一目錄+舊目錄合併；`sd_media_legacy.c:5` 舊 raw 合併、batch-header 隔離；殘尾截除 | reader/writer 同 raw 格式 |
| T-02-07 Phase2 測試 | 待硬體 | test_eeprom_blackbox 6＋search 2＋phase2 4＋test_sd_media 5 案 | Unity 未實跑 |

## Phase 3（8 項）

| 任務 | 判定 | 證據 | 備註 |
|---|---|---|---|
| T-03-01 I2S 雙通道 Core1 | 待硬體 | `audio_i2s.c:13,34-72` i2s_std、RX 32-bit stereo 取高 16 位、DMA desc/frame+auto_clear；`audio_engine.c:238-239` Core1 | 獨立時鐘互不阻塞待實測 |
| T-03-02 Soft-clip+音量 | 待硬體 | `audio_volume_core.h:29-52` tanh 飽和；`audio_volume.c:13,41-42` 1 秒防抖寫回 sys_config 單一真相（預設 70） | 無 "audio" NVS 雙來源；滿幅無破音待實測 |
| T-03-03 Barge-in 50ms | 待硬體 | `audio_barge_core.h:6` 50ms 預算；`audio_tx_ctrl.c:65-86` 原子旗標+disable 清 DMA+超時 log | 實際 <50ms 待上機量測 |
| T-03-04 PSRAM 500ms 預錄 | 待硬體 | `audio_preroll.c:33` MALLOC_CAP_SPIRAM；`audio_engine.c:83,109` extract 拼接/push；host stress C 通過 | 不吞字待實測 |
| G-07 TTS PSRAM 播放 | 待硬體 | `voice_cloud.c:20,75` 256KB PSRAM、`:144-212` content-type 不假設 mpeg、超限拒播；`audio_tts_mem.c:43-60` 未知 type 拒絕不誤播 | 無 SD 播放/barge-in/洩漏待上機；SD cache 非必要條件已成立 |
| T-03-05 5 秒等待窗 | 待硬體 | `voice_chat_core.h:2-3,32,72-74` 5000ms+VAD +20%；`voice_chat.c:82-91` scale 1.2 | 追問/噪音自激待實測 |
| T-03-06 本地 WAV 錄音 | 待硬體 | `local_recorder.c:32` PSRAM 中繼、`:97` 空間檢查；`local_recorder_writer.c:59,100,135-136` 4096B 分塊 Core1、上限/空間不足安全存檔；`local_recorder_core.h:70` 同秒 _2 避碰撞、`/sdcard/rec/` | 10 分鐘連續錄音待實測；free_mb==0 門檻較粗（<1MB 才停） |
| T-03-07 Phase3 測試 | 待硬體 | test_audio_engine 8＋tts 3＋recorder 5＋phase3 5 案 | Unity 未實跑 |

## Phase 4（8 項）

| 任務 | 判定 | 證據 | 備註 |
|---|---|---|---|
| T-04-01 16x24 字模 | 待硬體 | `ssd1306_fonts.c:5` font[11][48]、`:82` 繪製 | 清晰度待目視 |
| T-04-02 五態圖示 | 待硬體 | `ssd1306_fonts.c:90,123-126` 5 態×2 幀 16x16；`ssd1306_fonts.h:11-12` 500ms 切換 | |
| T-04-03 三級調光 | **部分** | `oled_dimmer.h:11-14` 0x10/0x7F/0xFF+3000ms 遲滯；`oled_dimmer.c:41,82` 區間判定+0x81 指令 | **缺口：`auto_dimming_en` 設定全域無消費者**（僅 config/web 欄位，grep 無 dimmer 讀取），關閉自動調光無效；三級值/遲滯本身正確，頻閃待實測 |
| T-04-04 頂部狀態列 | 待硬體 | `oled_render.c:36-59` ONLINE/OFFLINE[WEB]、Sync:n、!90% 閃爍、SGP41 警告常駐、Wi-Fi 圖示 | Sync 來源僅 EEPROM 未同步（見 G-10）；SD 圖示待確認渲染 |
| T-04-05 中央主視覺 | 待硬體 | `oled_render.c:66-95` HH:MM:SS 大時鐘、五態圖示、REC+時長 | |
| T-04-06 底部雙頁輪播 | 待硬體 | `oled_render.c:99-144` 4 秒切頁、Page0 溫濕光、Page1 VOC/NOx+評級/warmup/invalid 明示；`oled_ui.c:13` 10 FPS | CPU<2% 待實測 |
| G-08 SGP41 警告狀態機 | 待硬體 | `sgp41_warn.c:6-11` 預設 250/100、`:41-43` 觸發 ≥/解除 ≤90%、`:55-65` 冷卻 10 分鐘/0 僅邊緣；`app_sgp41_warn.c:54,67-76` OLED 常駐+設定套用；host stress E 通過 | warmup/invalid 不誤報；與 TTS/錄音優先序以 audio_busy 延後；實測待上機 |
| T-04-07 Phase4 測試 | 待硬體 | test_oled_ui 4 案（輪播/遲滯/警告/越界） | Unity 未實跑 |

## Phase 5（9 項）

| 任務 | 判定 | 證據 | 備註 |
|---|---|---|---|
| G-09 按鍵/AP 狀態機 | 待硬體 | `button_core.h` 全狀態機（50ms 消抖、<1.5s 短按、1.5~3 無效、3~10 放開 Web、≥10 factory 不先切 Web、boot guard）；`ap_setup_core.h` 逾時邏輯；test_button 6 案 | 手勢邊界待上機 |
| T-05-01 Xiaozhi-Setup APSTA | 待硬體 | `ap_setup_core.h` SSID/IP 常數+gentle 切換決策；`net_wifi_apply.c:100` WIFI_AUTH_OPEN、`:168,180` APSTA | STA 不中斷待實測 |
| T-05-02 AP 5 分鐘逾時 | 待硬體 | `ap_setup_core.h` TIMEOUT 300000ms、first_setup 不逾時、poll 不重置；`web_dashboard.c:20` 輪詢不記活動、`:95` 頁面載入才記；`net_mode_ctrl.c:132` 儲存成功立即關 | |
| T-05-03 Web 表單+NVS | 待硬體 | `index.html:156-157` SGP41 readonly 顯示、欄位齊全（Wi-Fi/Base URL/Token/cloud/NTP/間隔/警告/音量/錄音/SD）；`web_form.c:203-205` 後端強制 SGP41=1；`main.c:78-89` 儲存即時套用 | 另有規格外 wifi_enabled/psram_window_hours 欄位 |
| T-05-04 敏感遮罩 | 待硬體 | `web_form.c:230-257` 只回 has_pass/has_token；`web_form.c:172-183` 留空不修改+clear 明確清除；`index.html:103-117` password 欄位留空維持 | 明文不回傳已成立；上機驗證待做 |
| T-05-05 Dashboard API | 待硬體 | `web_dashboard.c:25-49,63-105` /api/status+2 秒輪詢；`web_dashboard_core.h:86-90` JSON 欄位齊全、warmup/invalid 回 null 不造假 | sync_pending 僅 EEPROM（見 G-10） |
| G-10 Web 後端強制/Dashboard 來源 | **部分** | `web_validate.c:41-56,74-95` 全欄位 validation、ws/wss 拒絕（test_web_config:133-134）；`cloud_client.c:184-238` 測試連線 /v1/health 不動資料 | **缺口二**：(1) Dashboard/OLED `sync_pending` 只計 EEPROM 未同步，不含 SD .bin 待上傳，排空期間顯示偏低；(2) `psram_window_hours` 設定無消費者（統計窗寫死 3600s，`app_storage_sync.c:66`），調整無效 |
| G-06A 雲端協定裝置端 | 待硬體 | `cloud_proto_core.h:24` ≤50/批、`:80-84` backoff 5s→5min、`:88-102` 單 epoch 不跨 65535+CRC 停批、`:139-140` JSON v1/batch_id、`:214-267` ACK 嚴格驗證 partial 只推前綴、無 ACK body 視未確認；`cloud_client.c:55-58` Bearer+X-Device-Id；test_cloud_proto 6 案 | mock 驗證在 Unity/host 邏輯層；真實後端連線屬 G-06B 待測 |
| T-05-06 Phase5 測試 | 待硬體 | test_net_manager 7＋web_config 9＋dashboard 3＋button 6＋cloud_proto 6 案 | Unity 未實跑 |

## Phase 6（7 項）

| 任務 | 判定 | 證據 | 備註 |
|---|---|---|---|
| T-06-01 FIFO 三階段排空 | 待硬體 | `sync_pipeline.c:2-10,137-168` SD→EEPROM→LIVE、驗證 pass、backoff；`sync_pipeline_core.h:16-24` 階段定義；host stress B（10 萬筆去重）通過 | partial ACK/重開續傳待上機+真後端 |
| T-06-02 按鍵四重手勢 | 待硬體 | `button_core.h` boot >300ms Unity（`main.c:192-196`）+日常手勢；`net_button.c:43-51` Web 切換/factory；`net_config_store.c:199-224` factory 抹 NVS 重啟 | |
| T-06-03 NTP+DS3231 | 待硬體 | `time_sync.c:25,86-93` esp_sntp 設定伺服器+pool.ntp.org 備援、`:45-59` 回寫 DS3231；`time_sync_core.h:16-17` 預設值；`main.c:53-67` got-IP 啟動 | 5 秒內校時/斷電走時待實測 |
| T-06-04 main 組裝 | 待硬體 | `main.c:165-246` 初始化序（NVS→board→Unity 分流→EEPROM/SD/seq→sensor Core0→audio Core1→OLED→net Core0→按鍵）、單點失敗降級、246 行 | Watchdog/平穩啟動待上機 |
| G-06B 後端 MVP | **部分** | `backend/app.py:71-114` health/batch/voice 501 stub；`store.py` PK (device,epoch,seq) 去重+前綴 partial ACK；`validation.py:93-101` 連續 seq/不跨圈；pytest **21 passed**（本次實跑）；Token 只存 SHA-256 | 程式面完成；部署位置未定、裝置真連線未測（規格允許 voice stub）；accepted_to 以 seq_from+accepted-1 計，靠 validation 連續性保證成立 |
| T-06-05 整合壓力驗收 | **部分** | host stress 全通過（本次實跑）；ACCEPTANCE_CHECKLIST.md 已備；test_phase6_acceptance 4＋stress 1 案編入 | 拔電 5 次/無 SD 對話/2 小時長效（SRAM min>2KB、PSRAM 洩漏）皆未執行，依規格不得勾選 |
| G-12 文件一致性 | **部分** | tasks.md:37-48 核對結論已寫入；舊敘述（2040/TTS 存 SD/線性調光/MP3 錄音）grep 無殘留引用 | 小殘留：`test_psram_cache.c:11` 註解仍寫 32768×16B（record 已 32B）；`board_calc_crc16` 工具函式+測試仍在，易誤導未來開發者 |

## 特別核對項

| 項目 | 結論 | 證據 |
|---|---|---|
| SGP41 固定 1 秒 | ✅ 三層強制 | hub tick 1000ms 固定採樣 `sensor_hub.c:30,202`；Web readonly `index.html:156-157`；後端竄改強制 1 `web_form.c:205`＋載入校正 `net_config_store.c:139`＋test_web_config:49,270-274 |
| EEPROM 不覆寫未同步 | ✅ | 只寫空白/已處理/修復 slot，滿載轉存失敗回 NO_MEM 持續警告 `eeprom_blackbox.c:157-175`；watermark 只在 SD 落盤/ACK 後推進 |
| AP 逾時 | ✅ | 首次配網不逾時、日常 5 分鐘、Dashboard 輪詢不重置、儲存成功立即關（T-05-02 列） |
| 按鍵手勢 | ✅ | 短按放開/barge-in 優先、1.5~3 無效、3~10 放開切 Web、滿 10 秒 factory、boot 分離（button_core.h） |
| Token 遮罩 | ✅ | 只回 has_token/has_pass、留空不覆寫、clear 明確操作、後端只存雜湊、log 不印 Token `cloud_client.c:9` |
| ACK 冪等 | ✅ | batch_id 確定性、重傳不改 seq、後端 PK 去重回同 ACK、partial 只推前綴、無 ACK body 視未確認、backoff 不高速重試 |
| SD purge | ✅ | 低於 sd_warn_free_mb（預設 100、50~1000 可調）只刪最舊 .synced，永不刪 .bin/錄音 `sd_media_logger.c:207-230` |
| OLED 對比三級 | ⚠️ 值正確、開關未接 | 0x10/0x7F/0xFF+3 秒遲滯正確；`auto_dimming_en` 無消費者（T-04-03 部分） |
| 300 行上限 | ✅ | 自寫 .c/.h 最大 299 行；dr_mp3.h 第三方除外 |
| Core 分配 | ✅ | sensor/net/web(httpd core_id=0 `web_config.c:162`)/voice_cloud/button/SR-bridge = Core0；audio IO/TX/SR feed+detect/recorder writer = Core1；OLED 渲染 Core1（規格未定，不衝突） |
| PSRAM/DMA | ⚠️ 大致符合 | 512KB 統計環 `main.c:42,200`、500ms 預錄、錄音中繼、TTS 256KB 皆 MALLOC_CAP_SPIRAM；AEC/SR ring struct 用 INTERNAL；**DMA 描述符無顯式 MALLOC_CAP_DMA**，靠 IDF I2S driver 內部分配（`audio_i2s.c:34-35,66-68` 只設 desc/frame 數）——功能上由 driver 保證 internal，但紅線文字的顯式配置證據缺席，待上機 log 確認 PSRAM 模式/容量 |

## 決策紀錄 12 條對照

1. 13 題選 A/第 7 題 B ✅ 2. 只補施工缺口 ✅（G 任務皆有理由） 3. 設定以 sys_config 為主 ✅（多出 psram_window_hours/wifi_enabled 兩欄，屬相容保留） 4. SGP41 1 秒 ✅ 5. 警告 B 方案 ✅（250/100/遲滯 10%/冷卻 10 分/OLED 常駐） 6. EEPROM 不覆寫+watermark+seq 接續/epoch ✅ 7. 按鍵 ✅ 8. AP/Web ✅ 9. OLED 三級+遲滯 ✅（開關未接見上） 10. SD .synced 序號/purge/raw 32B ✅ 11. 錄音 WAV /sdcard/rec/ ✅ 12. G-06A/B 拆分、Base URL、Token 128、Device ID eFuse MAC、JSON v1 ≤50、ACK/去重 ✅（後端部署與真連線待定）

## 部分項彙總（6 項，無「不符合」）

1. **T-02-03**：二分搜尋改全掃描（理由充分，違反 ≤10 迭代/<10ms 文字；待量測或修訂規格）。
2. **T-04-03**：`auto_dimming_en` 設定無消費者，關閉調光無效。
3. **G-10**：sync_pending 不含 SD 待上傳；`psram_window_hours` 無消費者。
4. **G-06B**：後端程式+pytest 完成，部署未定、裝置真連線未測。
5. **T-06-05**：僅 host 壓力通過，硬體驗收（拔電/無 SD/2 小時）未執行。
6. **G-12**：文件大致一致，殘留過時註解（psram_cache 測試 16B）與 CRC16 工具函式。

其餘 45 項「待硬體」為實作+Unity 案例齊全、待上機實跑（Unity、感測實測、斷電、長效、真後端），依規格不得先行勾選。


---

## 追記（2026-12-12 上午）

上方「重要（原未修）」1～3 已修：Web 設定僅 AP 介面可改、區網唯讀
Dashboard 回 403（`b74213d`）；audio busy 單一狀態機 + generation，
警示音不打斷 TTS、不誤開聆聽窗（`5fe3652`）；AP 狀態加鎖、Wi-Fi
切換失敗 1s→30s 退避重試上限 8 次（`51295b0`）。驗證：build
0 warning、host 測試通過、backend pytest 25 passed。推送核准逾時
未執行，GitHub 仍停在 `041389d`；54 檔推送待 Lin 回覆後重推。
硬體驗證（Unity 上機等）仍未執行，規格矩陣判定不因此改變。
