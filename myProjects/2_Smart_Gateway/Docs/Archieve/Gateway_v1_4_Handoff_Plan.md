# Smart Gateway — Onloi BLE Gateway Protokolü v1.4 Analiz & Devir Planı

> **Remote Agent İçin Devir Notu**
>
> - **Durum:** ESP32-C6 / ESP-IDF (NimBLE) Smart Gateway firmware'inin `Docs/Onloi_BLE_Gateway_Protocol_v1_4.md` (v1.4) ve Onloi Smart Lock Protocol v2.20 dokümanlarına göre incelemesi **tamamlandı**.
> - **Kod Değişikliği:** **Henüz hiçbir firmware dosyasında değişiklik yapılmadı.** Kullanıcı açıkça onay vermeden ve aşağıdaki 4 teyit sorusu netleşmeden kod düzenlemesine geçmeyin.
> - **Öncelikli Sıradaki Adım:** Kodlamaya başlamadan önce Bölüm 5'teki 4 teyit sorusunun (3 kripto çelişkisi + backend canlılık durumu) cevabını alın. Alt cihaz (kilit) firmware kodu bu ortamda erişilebilirse ilk 3 soruyu doğrudan alt cihaz kodundan doğrulayabilirsiniz.
> - **İlgili Repo Dokümanları:**
>   - `Docs/Onloi_BLE_Gateway_Protocol_v1_4.md`
>   - `Docs/Onloi_SubDevice_OTA_Protocol_Report_v2_19.html`
>   - `Docs/Konu Onloi Protocol BLE Alt Cihaz (v2.19) —.txt`
>   - `Docs/Smart_Gateway_Release_Notes_v1.3.0.txt`
>   - `Docs/Protocol_Analysis_Report.md`

---

## 1. Ana Problem ve Hedef Mimari

### Ana Problem
Alt cihazlar (kilit / sensör) mobil uygulama üzerinden doğrudan telefon BLE'si ile bağlandığında sunucuya veri gönderebiliyor; ancak telefon BLE bağlantısı koparıldığında Smart Gateway üzerinden sunucuya veri gönderemiyor.

### Hedef Akış (v1.4 & Sunucu Ekibi Kararı)
- **Yol A (GW Online — Öncelikli):**
  - Sunucu/App her komutu ve yanıtı (`REMOTE_OPEN`, `TIME_SYNC` yanıtı, `PIN_ENTERED`/`NFC_SCANNED` yetki yanıtı, `FP/NFC_ENROLL_START` vb.) önce GW üzerinden **`/gateway/{id}/command`** topic'ine **plaintext Onloi frame hex** olarak gönderir.
  - BLE oturumu ve kriptografi (`SESSION_INIT`, `SEQ`, AES-256-GCM şifreleme/deşifre) tamamen **GW** tarafındadır.
  - GW, alt cihazdan gelen event ve yanıtları deşifre edip **`/gateway/{id}/notify`** topic'ine `decrypted_data` ile yayınlar.
- **Yol B (GW Offline — Mobil Fallback):**
  - GW offline ise mobil uygulama alt cihaza doğrudan telefon BLE'si ile bağlanır (`localKey` ile `SESSION_INIT`) ve işlemi internet erişimi geldiğinde `POST /v1/devices/{id}/events` ile sunucuya bildirir.
- **Kenar Durum (GW fişte ama internet/MQTT kopuk):**
  - Alt cihaz tek bağlantılıysa (**Politika B**), telefonun Yol B ile bağlanabilmesi için GW, MQTT belirli bir süre (örn. 30–60 sn) kopuk kaldığında tuttuğu BLE bağlantılarını serbest bırakmalıdır.

### Görseller + `.md` İncelemesiyle Kesinleşen Konular
1. **`subkey_sync` (Bölüm 6.2.5 & 7.3):** Telefonla claim edilmiş cihazların `localKey` bilgisi `/gateway/{id}/subkey_sync` (veya alternatif olarak `/command` içi inline `localKey`) ile GW'ye gönderilir; GW `/subkey_sync/ack` döner. Key olmadan GW `SESSION_INIT` yapamaz ve telemetri alamaz.
2. **Komut / Telemetri / Bağlantı Sürekliliği (Bölüm 7 & 8):** Spontane event'ler (`LOCK_OPENED`, `PIN_ENTERED`, `TIME_SYNC`, `OFFLINE_LOG_BATCH` vb.) ve çok adımlı enroll akışları için GW **AUTHENTICATED** oturumu açık tutmalıdır (isteğe bağlı ürün politikası: N dakikalık idle timeout).
3. **Online Takibi (Bölüm 5.1):** MQTT Keep-Alive **30 sn** (LWT bunun üstünde), `/gateway/{id}/status` topic'ine **her 60 sn'de bir** heartbeat publish, sunucu timeout penceresi **90 sn** (heartbeat × 1.5).

---

## 2. Tespit Edilen 5 Ana Kök Neden (Kod Referanslarıyla)

### ① Otomatik Bağlantı Yok + 15 sn Agresif Idle Disconnect
- `Firmware/components/ble_manager/include/ble_manager.h:33` — `BLE_OP_AUTO_CONNECT` tanımlı ve `Firmware/components/ble_manager/ble_manager.c:2027-2031` içinde işleniyor, **ancak hiçbir yerden kuyruğa atılmıyor** (`ble_manager.c:558`: `On-Demand BLE: do not auto-connect 24/7`).
- `Firmware/components/mqtt_manager/mqtt_manager.c:963-1010` — `/subkey_sync` anahtarı NVS'ye kaydediyor fakat BLE bağlantısı başlatmıyor.
- `Firmware/components/ble_manager/ble_manager.c:2022-2024, 2050-2065` — `idle_timeout_ms = 15000` sonrası `ble_gap_terminate()` çağrılıyor. v1.4 Bölüm 7.2, 8.4 ve 13.4 gereği alt cihaz yalnızca `AUTHENTICATED` peer'lara notify atar; GW oturumu açık tutmalıdır.

### ② NimBLE MAC Byte Sırası Tersliği
- NimBLE `ble_addr_t.val[6]` adresleri **little-endian (LSB-first)** tutar (`ble_manager.c:797-798` kendi adresini `[5]..[0]` basıyor).
- `ble_manager.c:478` `event->disc.addr.val` dizisini çevirmeden kopyalıyor.
- `mqtt_manager.c:1577` ters MAC yayınlıyor (ayrıca `scan_report` içinde `addr_type` alanı eksik).
- `ble_manager.c:833` ters `peer->mac` değerini doğrudan `peer_addr.val` içine koyuyor.
- **Sonuç:** Telefonla claim edilmiş (MSB-first MAC) cihazla eşleşme bozuluyor ve bağlantı zaman aşımına düşüyor.

### ③ 60 sn Periyodik MQTT Heartbeat Eksikliği
- v1.4 Bölüm 5.1 gereksinimi:
  - MQTT Keep-Alive: **30 sn** (LWT bunun üstüne kurulu)
  - Uygulama Heartbeat: **`/gateway/{id}/status`** topic'ine **her 60 sn'de bir** `{"status":"online","version":"...","localKeyVersion":1}`
  - Sunucu timeout penceresi: **90 sn**
- `Firmware/components/mqtt_manager/mqtt_manager.c:828-840` — `status: online` yalnızca `MQTT_EVENT_CONNECTED` anında **1 kez** yayınlanıyor. 90 sn sonra sunucu GW'yi offline/unknown işaretleyebilir.

### ④ BLE Uplink/Downlink Frame, SEQ ve Concurrency Hataları
- **Parçalı RX reassembly yok** (`ble_manager.c:626-637`): MTU=23'te çoklu notification'lar (örn. 67B `SESSION_INIT` cevabı, `OFFLINE_LOG_BATCH`) `rx_notify_buf` üzerine yazıp CRC hatasıyla düşüyor.
- **`REQ (0x01)` ve `ACK (0x05)` deşifre edilmiyor** (`ble_manager.c:682` yalnızca `RESP` ve `EVENT` kontrol ediyor → kilit kaynaklı `TIME_SYNC` şifreli kalıyor).
- **Paylaşımlı `last_seq` / `REPLAY_DETECTED (0x02)` çakışması:**
  - v1.4 Bölüm 13.4–13.5 örnek kodunda alt cihaz tek `ctx->last_seq` sayacını hem giden event'lerde artırıyor hem gelen frame'de `incoming_seq > last_seq` şartı arıyor.
  - GW (`ble_manager.c:1095`) sadece `++peer->local_seq` artırdığı için, kilit birkaç event attıktan sonra GW'nin sonraki komutu kilitte `REPLAY_DETECTED (0x02)` yer.
  - Ayrıca dönen aynı-SEQ `RESPONSE` GW'nin kendi `ble_manager.c:646` kontrolünde düşebilir.
  - `peer_reset_state()` (`ble_manager.c:201-227`) `local_seq = 0` sıfırlamıyor; aynı SEQ'li `ACK RECEIVED/COMPLETED` çiftleri de replay diye atılıyor.
- **Downlink `RESPONSE` blokajı** (`ble_manager.c:1150-1163`): Sunucunun `/command` ile gönderdiği `MSG_TYPE_RESP (0x02)` yanıtlarında (örn. `TIME_SYNC` veya `PIN_ENTERED` cevabı) GW alt cihazdan 8 sn cevap bekleyip kuyruğu kilitliyor ve sahte timeout üretiyor.
- **Buffer race:** NimBLE task'ındaki `BLE_GAP_EVENT_NOTIFY_RX`, `ble_cmd_listener_task` okurken `peer->rx_notify_buf` üzerine yazıyor; spontane event'ler aktif komut/OTA akışını bozabiliyor.
- **Topic / ACK eksikleri:** `mqtt_manager_subscribe_subdevice` (`mqtt_manager.c:606`) sadece `.../cmd`'ye abone (`.../reply` yok); `mqtt_manager.c:928` kuyruğa atar atmaz erken `ACK COMPLETED (0x03)` gönderiyor.

### ⑤ NVS Subkey Anahtarının MAC Bazlı Olması
- `Firmware/components/config_manager/config_manager.c:200-230`: NVS blob'ları MAC string ile anahtarlanıyor.
- `subkey_sync` sıfır/boş MAC ile gelirse (örn. iOS direct claim) kayıtlar birbirini eziyor; MAC sonradan güncellenirse yetim kayıt kalıyor.

---

## 3. Ek Firmware Bulguları (Dayanıklılık, Güvenlik, OTA)

- **Kritik Wi-Fi Boot NVS Silme Bug'ı** (`Firmware/main/main.c:415-423`, `Firmware/components/wifi_manager/wifi_manager.c:33-40`):
  - Açılışta Wi-Fi 10 sn bağlanamazsa `config_manager_reset()` tüm Wi-Fi, MQTT ve subkey kayıtlarını siliyor.
  - `wifi_manager.c` 5 deneme sonrası yeniden bağlanmayı sonsuza kadar bırakıyor.
- **Reset Komutlarının Ayrılmaması** (`mqtt_manager.c:394-406, 1074-1086`, `Firmware/components/ble_manager/ble_server.c:594-609`):
  - `config_wifi_reset()` ve `config_server_disconnect()` (`config_manager.c:532-559`) hiç çağrılmıyor; tüm reset komutları fabrika ayarına dönüyor.
- **Onboarding / BYOC Güvenlik ve Temizlik** (`ble_server.c:385`, `main.c:373-413`, `mqtt_manager.c:1727`):
  - `GET_SSIDS` yanıtı `KEX_INIT` sonrası hâlâ şifresiz gönderiliyor.
  - `main.c` içinde eski HTTPS `/v1/gateways/claim` ve hardcoded `mqtt.onloi.com` / `"mqttuser"` kalıntıları duruyor.
  - TLS tespiti `mqtts://` / `mqtt_flags & 0x01` yerine `port == 8883` ile yapılıyor.
- **Alt Cihaz OTA Sorunları** (`ble_manager.c:1646-1844`, `Firmware/components/ota_manager/ota_manager.c:690`):
  - `FIRMWARE_STATUS` içinde `OTA_ERR_*` yerine `BLE_STATUS_*` gönderiliyor.
  - 15 sn idle disconnect `BLE_OTA_FINISH` sonrası STM32 UART durum event'lerini kesiyor.
  - `ota_manager.c:690` içinde `sk.mac` sıfırsa `p->sub_mac` fallback'i kullanılmıyor.

---

## 4. v1.4 Protokol İç Çelişkileri & Kodlama Öncesi 4 Teyit Sorusu

Aşağıdaki **4 madde** netleşmeden kripto ve topic uyarlamasında varsayım yapılmamalıdır:

1. **`SESSION_INIT` `ackProof` anahtarı:**
   - **Bölüm 5.2 (tablo):** `HMAC-SHA256(localKey, deviceEphemeralPubKey || connNonce)[0:16]` — mevcut GW kodu (`ble_manager.c:992`) **`localKey`** kullanıyor.
   - **Bölüm 13.3 (örnek C kodu):** `ctx->session_key` kullanıyor.
   - **Soru:** Alt cihaz ve mobil app hangisini kullanıyor?

2. **HKDF `info` uzunluğu (`"onloi-gw-session-v1"`):**
   - **Bölüm 11.5 (tablo):** 19 karakter string (`strlen` = **19**) — mevcut GW kodu (`ble_manager.c:1010` ve `ble_server.c`) **19** kullanıyor.
   - **Bölüm 13.3 (örnek C kodu):** `\0` null-terminator dahil **20** geçiyor.
   - **Soru:** Alt cihaz C firmware'inde `19` mu `20` mi kullanıldı?

3. **Şifreli `PAYLOAD` formatı & 12-byte GCM Nonce yerleşimi:**
   - **Bölüm 7.1, 8.1 (`REMOTE_OPEN`, `PAYLOAD_LEN=29` = 12B nonce + 1B ct + 16B tag) ve 11.6 byte dökümleri:** Payload içinde açık `nonce[12] || ciphertext || tag[16]` gösteriyor.
   - **Bölüm 11.5 metni ve Bölüm 13.4 örnek C kodu:** Nonce taşımıyor, sadece `ciphertext || tag[16]` gönderiyor — mevcut GW kodu (`ble_manager.c:685, 1091`) da nonce taşımıyor.
   - **IV türetimi belirsizliği:** Bölüm 8.1/11.5 `connNonce XOR BE64(SEQ)` diyor ama `connNonce` 8 byte olduğu için 12 byte IV hizalaması tanımsız ve `derive_nonce()` gövdesi dokümanda yok. Mevcut GW `build_session_gcm_nonce` yerleşimi fiilen `conn_nonce[0..7] || 0x00, 0x00 || BE16(seq)` üretiyor.
   - **Soru:** Alt cihaz/mobil tarafı (a) `ciphertext || tag[16]` mi yoksa `nonce[12] || ciphertext || tag[16]` mı kullanıyor, (b) 12-byte IV dizilimi tam olarak nedir?

4. **Backend v1.4 canlılık durumu:**
   - **Soru:** Uzak sunucu şu an `subkey_sync` + `/gateway/{id}/command` (plaintext hex JSON) + `/gateway/{id}/notify` (`decrypted_data`) + `/gateway/{id}/status` (60 sn heartbeat) akışını aktif olarak kullanıyor mu, yoksa hâlâ `onloi/v1/d/{subId}/cmd` & `event` binary topic'lerinden de veri bekliyor mu?

---

## 5. Revize Edilmiş 4 Fazlı Uygulama Planı

> Not: Aşağıdaki fazlara **yalnızca** Bölüm 4'teki 4 soru netleştikten ve kullanıcı uygulama onayı verdikten sonra başlanacaktır.

### Faz 1 — Alt Cihaz Bağlantısı ve Kesintisiz Veri Akışı (Ana Sorun Çözümü)
1. NimBLE MAC byte sırasını tek standartta düzelt (insan/JSON MSB-first ↔ NimBLE `ble_addr_t` LSB-first yardımcı fonksiyonları) ve `scan_report` JSON'una `addr_type` ekle.
2. `subkey` NVS depolamasını MAC yerine `device_id` / slot tabanlı yap (sıfır MAC çakışmasını ve yetim kayıtları önle).
3. Boot sonrası (MQTT bağlanınca), `/subkey_sync` geldiğinde ve pasif taramada bilinen alt cihaz görülünce **otomatik BLE connect + `SESSION_INIT`** başlat (backoff'lu reconnect).
4. 15 sn'lik agresif idle disconnect'i kaldır; AUTHENTICATED oturumu spontane event ve enroll için açık tut. GW'nin MQTT bağlantısı uzun süre (örn. 30–60 sn) kopuk kalırsa Politika B uyumluluğu için BLE bağlantılarını serbest bırak.
5. `/gateway/{id}/status` için **60 sn periyodik heartbeat** ve **30 sn MQTT Keep-Alive** ekle.

### Faz 2 — BLE Kripto, SEQ ve Frame Stabilitesi
1. Bölüm 4'te teyit edilen 3 kripto kuralına (`ackProof`, HKDF `info` len, nonce/payload yapısı) göre `ble_manager.c` ve `ble_server.c` hizalaması yap.
2. Paylaşımlı `last_seq` çakışmasını çöz: giden frame'lerde `seq = max(local_seq, last_remote_seq) + 1` (uint16 wraparound ile), `peer_reset_state()` içinde `local_seq = 0`, ve aynı-SEQ `RESPONSE`/`ACK` istisnası.
3. Central RX tarafına **multi-packet BLE notification reassembly** (SOF + `PAYLOAD_LEN` tabanlı) ve NimBLE callback ↔ command task arasında buffer yarışını önleyen izole kopyalama/kuyruk ekle.
4. `MSG_TYPE_REQ (0x01)` (örn. `TIME_SYNC`) ve `MSG_TYPE_ACK (0x05)` deşifresini + `/notify` relay'ini ekle; downlink `MSG_TYPE_RESP (0x02)` gönderiminde gereksiz 8 sn cevap beklemesini kaldır.
5. `onloi/v1/d/{subId}/...` hâlâ kullanılıyorsa `.../reply` aboneliğini ekle ve kuyruk aşamasındaki erken `ACK COMPLETED (0x03)` hatasını düzelt.

### Faz 3 — Dayanıklılık, Onboarding ve Reset Ayrımı
1. `main.c:415-423` açılışta Wi-Fi 10 sn bağlanamazsa tüm NVS'yi silen `config_manager_reset()` çağrısını kaldır; `wifi_manager.c:33-40` içinde 5 denemeden sonra süresiz backoff ile yeniden bağlan.
2. `WIFI_RESET` / `SERVER_DISCONNECT` / `UNCLAIM (0x73)` / `FACTORY_RESET (0x50)` komutlarını ayır (`config_wifi_reset()` ve `config_server_disconnect()` aktif kullanılsın).
3. `ble_server.c:385` `GET_SSIDS` yanıtını `KEX_INIT` sonrası şifrele; TLS tespitini `mqtts://` / `mqtt_flags & 0x01` ile yap; eski HTTPS `/v1/gateways/claim` ve hardcoded broker kalıntılarını temizle.

### Faz 4 — Alt Cihaz OTA Düzeltmeleri
1. `FIRMWARE_STATUS` hata kodlarını `BLE_STATUS_*` yerine `OTA_ERR_*` olarak eşle.
2. `BLE_OTA_FINISH` sonrası STM32 UART güncellemesi bitene kadar BLE oturumunu açık tut.
3. `ota_manager.c:690` içinde `sk.mac` sıfırsa `p->sub_mac` fallback'ini düzelt.

---

## 6. Remote Projede Devam Etme

1. Bu dosyayı Git ile Remote'a push edin (veya **Remote Agents > Project Settings > Resources > Add Resource** ile yükleyin).
2. Remote'taki Smart Gateway projesinde yeni bir konuşma açıp şu mesajla devam edebilirsiniz:
   > `@Docs/Gateway_v1_4_Handoff_Plan.md` dosyasını oku. Şu ana kadar yapılan analiz ve plan orada özetlendi; henüz kod değişikliği yapılmadı. Bölüm 4'teki 4 soruyu birlikte netleştirip Faz 1'den başlayalım.
