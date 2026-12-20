# Onloi BLE Gateway Protokolü v1.4 — Teknik Tutarsızlık, Çelişki ve Eksiklik Raporu

**Tarih:** 17.12.2026  
**İncelenen Dokümanlar:**  
- [Onloi_BLE_Gateway_Protocol_v1_4.html](file:///c:/Users/gentek-ideapad/Documents/Presents/lock_iot_projects/myProjects/2_Smart_Gateway/Docs/Onloi_BLE_Gateway_Protocol_v1_4.html) ([.md versiyonu](file:///c:/Users/gentek-ideapad/Documents/Presents/lock_iot_projects/myProjects/2_Smart_Gateway/Docs/Onloi_BLE_Gateway_Protocol_v1_4.md))  
- [Onloi Protocol Documentation v2.20.html](file:///c:/Users/gentek-ideapad/Documents/Presents/lock_iot_projects/myProjects/2_Smart_Gateway/Docs/Onloi%20Protocol%20Documentation%20v2.20.html) (Karşılaştırmalı Referans)  
- Gateway Mevcut Firmware Referansı ([ble_manager.c](file:///c:/Users/gentek-ideapad/Documents/Presents/lock_iot_projects/myProjects/2_Smart_Gateway/Firmware/components/ble_manager/ble_manager.c), [ble_server.c](file:///c:/Users/gentek-ideapad/Documents/Presents/lock_iot_projects/myProjects/2_Smart_Gateway/Firmware/components/ble_manager/ble_server.c))  

**Hedef Ekipler:** Uzak Sunucu (Backend), Mobil App ve Alt Cihaz (Sub-Device Firmware) Yazılım Ekipleri

---

## Yönetici Özeti

`Onloi BLE Gateway Protokolü v1.4` dokümanı satır satır incelendiğinde ve `Onloi Protocol v2.20` ile çapraz kontrol edildiğinde; **kriptografik el sıkışma (ECDH/HKDF/AES-GCM)**, **payload byte dizilimi**, **MQTT/HTTPS mimarisi** ve **BLE advertising formatı** konularında iki tarafın birbiriyle haberleşmesini doğrudan engelleyecek (breaking) **13 adet kritik çelişki ve eksiklik** tespit edilmiştir.

Entegrasyon sırasında paket reddi (`AUTH_FAILED`, `GCM Decrypt Error`, `CRC/Length Error`) yaşanmaması için aşağıdaki maddelerin **Sunucu, Mobil App ve Alt Cihaz** ekipleri tarafından teyit edilip tek bir standartta kesinleştirilmesi gerekmektedir.

---

## Kategori A — Kriptografi ve Oturum Güvenliği Çelişkileri (Kritik / Engelleyici)

### A1. `SESSION_INIT (0x70)` — `ackProof` HMAC Anahtarı Çelişkisi (`localKey` vs `sessionKey`)
* **Nerede?** Bölüm 5 Adım 2 (Tablo) vs. Bölüm 13 Adım 3 (Örnek C Kodu).
* **Çelişki:**
  * **Bölüm 5 Adım 2 Tablosu:** Alt cihazın döndüğü `ackProof` için `HMAC-SHA256(localKey, deviceEphemeralPubKey ‖ connNonce)[0:16]` tanımını yapıyor (**Anahtar = `localKey`**).
  * **Bölüm 13 Adım 3 C Kodu:** `hmac_sha256_truncated(ctx->session_key, my_eph_pub, 32, conn_nonce, 8, resp_payload + 32, 16);` çağrısı yapıyor (**Anahtar = `session_key`**).
* **Mevcut GW Durumu:** GW firmware (`ble_manager.c:992`) doğrulamayı **`localKey`** ile yapmaktadır.
* **Sorulacak Karar:** Alt cihaz ve Mobil App `ackProof` hesabında `localKey` mi yoksa türetilmiş `sessionKey` mi kullanıyor?

---

### A2. `HKDF-SHA256` — `info` Parametresi ve Uzunluğu (`19` vs `20` vs Boş)
* **Nerede?** Bölüm 2 Adım 3, Bölüm 5 Adım 2, Bölüm 11.5 ve Bölüm 13 Adım 3.
* **Çelişki:**
  1. **Uzunluk Hatası (19 vs 20 byte):** Bölüm 11.5'te `info="onloi-gw-session-v1"` (ASCII **19 byte**) olarak tanımlanmışken, Bölüm 13 Adım 3'teki örnek C kodunda `hkdf_sha256(..., (const uint8_t *)"onloi-gw-session-v1", 20, ...)` yazılarak C string sonundaki `\0` (null byte) dahil **20 byte** verilmiştir. HKDF'de 1 byte'lık `info` farkı tamamen farklı bir `sessionKey` üretir.
  2. **`KEX_INIT (0x71)` İçin `info` ve `salt` Belirsizliği:** Bölüm 2 Adım 3'te `KEX_INIT` için `sessionKey = HKDF-SHA256(X25519(myPriv, peerPub), salt=deviceId)` yazılmış; burada `info` parametresi hiç yazılmamış ve `salt=deviceId` değerinin **16 byte null-padded buffer** mı yoksa **`strlen(deviceId)` (örn. 11 byte)** mı olduğu belirtilmemiştir.
* **Mevcut GW Durumu:** GW hem `KEX_INIT` (`ble_server.c:208`, `salt` = 16-byte null-padded `deviceId`) hem `SESSION_INIT` (`ble_manager.c:1009`, `salt` = 8-byte `connNonce`) için `info = "onloi-gw-session-v1"` ve **`info_len = 19` (`strlen`)** kullanmaktadır.
* **Sorulacak Karar:** Alt cihazda HKDF `info` uzunluğu `19` mu `20` mi? `KEX_INIT` sırasında da aynı `info` string'i ve 16-byte null-padded `deviceId` salt olarak mı kullanılıyor?

---

### A3. AES-256-GCM 12-Byte Nonce (IV) Türetme Formülü Tanımsız (`derive_nonce`)
* **Nerede?** Bölüm 5 Adım 2, Bölüm 8 Adım 1, Bölüm 10 Adım 3, Bölüm 11.5 ve Bölüm 13 Adım 4.
* **Çelişki / Hata:**
  * `connNonce` Bölüm 5 ve Bölüm 13'te **8 byte** (`uint8_t conn_nonce[8]`), `SEQ` ise **2 byte** (`uint16 BE`) olarak tanımlanmıştır.
  * Ancak Bölüm 11.5'te formül `nonce[12] = connNonce[0:12] XOR BE64(SEQ)` olarak verilmiştir. **8 byte'lık bir dizinin `[0:12]` aralığı yoktur (4 byte eksiktir)** ve 8 byte'lık `BE64(SEQ)` değerinin 12 byte'lık IV'nin başındaki `[0..7]` byte'larına mı yoksa sonundaki `[4..11]` byte'larına mı XOR'lanacağı tanımsızdır.
  * Bölüm 13 Adım 4'teki C kodunda `derive_nonce(ctx->conn_nonce, ctx->last_seq + 1, nonce);` çağrılmış fakat **dokümanda `derive_nonce()` fonksiyonunun kodu yazılmamıştır.**
* **Mevcut GW Durumu:** GW (`ble_manager.c:1527`) şu dizilimi kullanmaktadır:
  * `iv[0..7] = conn_nonce[0..7]`, `iv[8..11] = 0x00` yapılır; ardından `BE64(seq)` son 8 byte'a (`iv[4..11]`) XOR'lanır. (`seq` 16-bit olduğu için pratikte `iv = conn_nonce[0..7] || 0x00, 0x00 || BE16(seq)` olur).
* **Sorulacak Karar:** Alt cihaz ve Mobil App tarafındaki `derive_nonce` fonksiyonunun tam 12-byte dizilimi nedir?

---

### A4. Şifreli BLE Frame'lerde `PAYLOAD` İçinde `nonce[12]` Taşınıyor mu, Taşınmıyor mu?
* **Nerede?** Bölüm 7 Adım 1, Bölüm 8 Adım 1, Bölüm 11.5, Bölüm 11.6 ve Bölüm 13 Adım 4.
* **Çelişki:** Doküman iki farklı payload formatı gösteriyor:
  * **Format 1 (Açık Nonce'lu — `+28 byte` ek yük):** Bölüm 7 (`LOCK_OPENED`), Bölüm 8 (`REMOTE_OPEN`) ve Bölüm 11.6 (`UNCLAIM`) frame tablolarında ve hex byte-chip örneklerinde şifreli payload **`nonce(12) ‖ ciphertext(N) ‖ authTag(16)`** olarak çizilmiştir (örneğin 1 byte'lık `reason` için `PAYLOAD_LEN = 12 + 1 + 16 = 29 byte` gösterilmiş: `51..51 (12B nonce) | 01 (1B cipher) | E7..E7 (16B tag)`).
  * **Format 2 (Implicit Nonce'lu — `+16 byte` ek yük):** Bölüm 11.5 şifreleme tablosunda *"PAYLOAD yapısı: `ciphertext ‖ authTag(16)` — nonce ayrıca taşınmıyorsa bağlantı context'inden (`connNonce`+`SEQ`) türetilir"* denmiş ve Bölüm 13 Adım 4'teki `build_frame(..., ciphertext, len, tag)` C kodunda **12 byte nonce pakete eklenmemiştir**. Ayrıca `Onloi Protocol v2.20` Adım 50 (`BLE_OTA_START`) açıklamasında *"Plaintext ~54 byte (+16B GCM tag)"* denilerek açık nonce taşınmadığı varsayılmıştır.
* **Mevcut GW Durumu:** GW (`ble_manager.c:685, 1091, 1552`) `SESSION_INIT` sonrası tüm komut/event'lerde **Format 2 (`ciphertext ‖ authTag(16)`, toplam `+16 byte`)** kullanmakta; yalnızca `KEX_INIT` sonrası `KEY_DELIVER (0x72)` komutunda açık 12-byte IV (`purpose(1) ‖ nonce(12) ‖ ciphertext(32) ‖ tag(16) = 61 byte`) kullanmaktadır.
* **Sorulacak Karar:** Alt cihaz `SESSION_INIT` sonrası şifreli paketlerde başında 12 byte `nonce` bekliyor mu (`N + 28` byte), yoksa sadece `ciphertext ‖ tag` mi bekliyor (`N + 16` byte)? *(Ayrıca GCM AAD alanı `NULL / 0 byte` mı, yoksa frame header AAD olarak veriliyor mu?)*

---

### A5. `KEY_DELIVER (0x72)` — `purpose=0x02 (ROTATE)` Sırasında Nonce Kaynağı
* **Nerede?** Bölüm 3 Adım 5 vs. Bölüm 10 Adım 1.
* **Çelişki:**
  * `KEY_DELIVER` payload yapısı sabit 61 byte olarak `purpose(1) ‖ nonce(12) ‖ ciphertext(32) ‖ authTag(16)` şeklinde tanımlanmış.
  * `purpose=0x01 (CLAIM)` iken bağlantı `KEX_INIT` ile kurulduğu için `connNonce` yoktur; dolayısıyla payload içindeki rastgele `nonce[12]` ile GCM şifrelemesi yapılır.
  * Ancak `purpose=0x02 (ROTATE)` zaten `SESSION_INIT` ile kurulmuş **AUTHENTICATED** bir oturum üzerinden gönderilir (Bölüm 10 Adım 1). Bu durumda `KEY_DELIVER` frame'i iki kat şifrelenmiş mi olur, yoksa `KEY_DELIVER` kendisi zaten şifreli olduğu için dış katmanda tekrar şifrelenmeyip içindeki açık `nonce[12]` mi kullanılır?
* **Sorulacak Karar:** Alt cihaz `AUTHENTICATED` state'te `CMD=0x72` aldığında GCM IV olarak payload offset 1'deki 12 byte `nonce` alanını mı kullanıyor, yoksa `derive_nonce(connNonce, seq)` değerini mi?

---

### A6. Çift Yönlü Trafikte `SEQ` Sayacı Çakışması ve Replay Kontrolü
* **Nerede?** Bölüm 8 Adım 1, Bölüm 10 Adım 3, Bölüm 11.1 ve Bölüm 13 Adım 4–5.
* **Çelişki / Güvenlik Açığı:**
  1. **AES-GCM Nonce Reuse Riski:** Bölüm 11.1'de *"RESPONSE'ta REQUEST ile aynı SEQ değeri taşınır"* deniyor. Eğer REQUEST'i gönderen GW `SEQ=58` ile `nonce = derive(connNonce, 58)` kullanarak şifrelerse ve Alt Cihaz da RESPONSE dönerken yine `SEQ=58` ile aynı `sessionKey` ve aynı `nonce = derive(connNonce, 58)` kullanarak şifrelerse, **AES-GCM'de aynı `(key, nonce)` çifti iki farklı mesajda kullanılmış olur (kritik kriptografik zafiyet — authentication key recovery'ye yol açar)!**
  2. **Tek `last_seq` Sayacı Hatası:** Bölüm 13'teki örnek C kodunda hem gelen (`on_frame_received`) hem giden (`onloi_notify_event`: `++ctx->last_seq`) paketler için **tek bir `ctx->last_seq` değişkeni** kullanılmıştır. Eğer cihaz peş peşe 5 adet `EVENT` üretip `last_seq`'i 10'dan 15'e çıkarırsa, GW'nin bir sonraki göndereceği `SEQ=11` komutu cihazda `11 <= 15` nedeniyle **`STATUS_REPLAY_DETECTED (0x02)` hatasıyla reddedilir!** Ayrıca cihazdan gelen `PIN_ENTERED (SEQ=42)` event'ine sunucu/GW aynı `SEQ=42` ile `RESPONSE` döndüğünde (`v2.20 Adım 14` kuralı), `diff == 0` olduğu için yine `REPLAY_DETECTED` ile reddedilir!
* **Çözüm / Sorulacak Karar:**
  * Gelen ve giden sıra numaraları (`tx_seq` ve `rx_last_seq`) birbirinden tamamen ayrı tutulmalıdır.
  * AES-GCM IV türetiminde yön biti (örneğin `GW/Mobil→Cihaz` ve `Cihaz→GW/Mobil` için farklı byte/bit maskesi) kullanılıyor mu, yoksa mevcut alt cihazda direkt aynı formül mü çalışıyor?
  * Cihazın kendi başlattığı bir `EVENT` (örn. `PIN_ENTERED 0x12`) için beklediği `RESPONSE (0x02)` paketinde aynı `SEQ` geldiğinde cihaz bunu replay kontrolünden muaf tutuyor mu?

---

## Kategori B — BLE Protokolü ve Payload Yapısı Çelişkileri (v1.4 vs v2.20)

### B1. BLE Advertising Formatı Çelişkisi (`Manufacturer Data` vs `Service Data 0xFFF0`)
* **Nerede?** GW Protokolü v1.4 Bölüm 11.7 & Bölüm 13.6 vs. Ana Kilit Protokolü v2.20 Adım 1.
* **Çelişki:**
  * **GW v1.4 Bölüm 11.7:** Tüm Onloi cihazlarının (alt cihazlar dahil) **Manufacturer Specific Data (`0xFF`)** içinde 9 byte `[0x4F, 0x4B ("OK"), deviceCode[6], claimed(1)]` yayınladığını söylüyor.
  * **Kilit Protokolü v2.20 Adım 1:** Kilitlerin `deviceCode` değerini Scan Response paketinde **Service Data (`0x16`, UUID `0xFFF0`)** içinde yayınladığını (`09 16 F0 FF 4F 4B 30 33 31 32`), Local Name'in `OK0312_6044` olduğunu söylüyor ve **Manufacturer Data veya `claimed` byte'ı hiç bulunmuyor!**
* **Etki:** Alt cihazlar gerçekten v2.20'deki gibi `0xFFF0` Service Data yayınlıyorsa, GW'nin v1.4 Bölüm 11.7'ye göre Manufacturer Data arayan parser'ı cihazları `is_onloi: false` sanacak veya `claimed` durumunu okuyamayacaktır.
* **Sorulacak Karar:** BLE alt cihazlar gerçekte hangi AD yapısını yayınlıyor? `0xFF` Manufacturer Data (`"OK" + code + claimed`) mı, yoksa `0x16` Service Data (`0xFFF0`) mı, yoksa ikisi birden mi?

---

### B2. `LOCK_OPENED (0x10)` Payload Boyutu ve `localId` Hatası (3 Byte vs 5 Byte)
* **Nerede?** GW v1.4 Bölüm 7 Adım 1 vs. Kilit Protokolü v2.20 Adım 15 (ve v2.17 sürüm notu).
* **Çelişki:**
  * **GW v1.4 Bölüm 7 Adım 1:** `LOCK_OPENED` plaintext yapısını `[accessMethod(1), localId(2)]` = **3 byte** olarak göstermiş.
  * **Kilit Protokolü v2.20 Adım 15:** v2.17'den itibaren tüm protokolde `localId` 3 byte'a çıkarılmış ve `trigger(1)` alanı eklenmiştir: `[accessMethod(1), localId(3), trigger(1)]` = **5 byte**.
* **Etki:** Sunucu ve GW log/event ayrıştırıcıları v1.4'teki 3 byte örneğini baz alırsa `LOCK_OPENED` parse işlemi bozulur. v1.4'teki örnek, eski bir protokol sürümünden kalmıştır; v2.20 (5 byte) esas alınmalıdır.

---

### B3. `SET_CLOUD_CONFIG (0x06)` ve `CONNECT_WIFI (0x04)` Şifreleme ve Default Değer Farkı
* **Nerede?** GW v1.4 Bölüm 2 Adım 4–5 vs. Kilit Protokolü v2.20 Adım 6–8.
* **Çelişki:**
  1. **Şifreleme:** v2.20'de kilitlere `SET_CLOUD_CONFIG`, `GET_SSIDS` ve `CONNECT_WIFI` **şifresiz (düz GATT)** gönderilirken, GW v1.4'te `KEX_INIT` sonrası **AES-GCM şifreli** gönderileceği yazıyor; ancak Bölüm 2 Adım 4 notunda `SET_CLOUD_CONFIG` için *"AES-GCM taşınabilir"* gibi opsiyonel bir ifade kullanılmış (zorunlu mu, düz mü belirsiz).
  2. **Varsayılan `clientId` / `username`:** `clientIdLen = 0` olduğunda v2.20 `onloi_d_{deviceId}` derken, GW v1.4 `gw-{deviceId}` diyor.
* **Sorulacak Karar:** Mobil App, GW onboarding sırasında `SET_CLOUD_CONFIG (0x06)`, `GET_SSIDS RESPONSE (0x03)` ve `CONNECT_WIFI (0x04)` paketlerini `KEX_INIT` `sessionKey`'i ile şifreliyor mu, yoksa düz metin mi gönderiyor? (ve şifreliyorsa başında 12-byte açık IV var mı?)

---

### B4. Boş Payload'lu (`0 byte`) Komut/Yanıtların Şifreli Oturumda Gönderimi
* **Nerede?** Bölüm 11.5 vs. v2.20 (`PIN_ENTERED RESPONSE 0x12`, `BLE_OTA_FINISH 0x7A` vb.).
* **Eksiklik:** `PIN_ENTERED` doğrulama yanıtı veya `BLE_OTA_FINISH` gibi normalde `PAYLOAD_LEN = 0` olan mesajlar, `SESSION_INIT` ile kurulmuş şifreli BLE bağlantısı üzerinden gönderilirken:
  * `PAYLOAD_LEN = 0` (şifresiz/tagsiz) olarak mı gönderilecek?
  * Yoksa 0-byte plaintext üzerinden AES-GCM çalıştırılıp **sadece 16-byte `authTag` (`PAYLOAD_LEN = 16`)** (veya açık nonce varsa `12 + 16 = 28 byte`) olarak mı gönderilecek?
* **Mevcut GW Durumu:** GW (`ble_manager.c:1570`) 0-byte plaintext için 16-byte GCM `authTag` üretip `PAYLOAD_LEN = 16` göndermektedir. Alt cihazın da aynı davranışı beklediği teyit edilmelidir.

---

## Kategori C — Sunucu ↔ Gateway (MQTT / HTTPS / BYOC) Mimari Çelişkileri

### C1. "GW Firmware HTTPS Yapmaz / BYOC" Kuralı ile Bölüm 4 Adım 3 Çelişkisi
* **Nerede?** Bölüm 2 Adım 4 & 6 vs. Bölüm 4 Adım 3.
* **Çelişki:**
  * Bölüm 2 Adım 4 ve 6'da açıkça *"Firmware'de derlenmiş URL/IP yoktur; GW `api.onloi.com`'a HTTPS gitmez"* denmiş ve bu yüzden v1.4'te `subkey_sync` MQTT topic'i (Bölüm 6.2.5) eklenmiştir.
  * Ancak **Bölüm 4 Adım 3** güncellenmeden unutulmuş: *"GW kendi local key'ine sahip olmadığı için önce sunucudan çeker: `GET https://api.onloi.com/v1/gateways/{gwId}/devices/{devId}/local-key`"* yazmaktadır.
* **Etki:** GW firmware'inde REST istemcisi ve sabit API URL'si olmadığı için GW bu `GET` isteğini **atamaz**.
* **Sorulacak Karar:** Sunucu ekibi, telefonda doğrudan claim edilen (`POST /v1/devices/claim-direct`) veya GW'nin `scan_report`'unda `claimed: true` olarak gördüğü aynı hesaba ait alt cihazların key'lerini **GW'nin REST isteği atmasını beklemeden proaktif olarak `/gateway/{gwId}/subkey_sync` MQTT topic'inden GW'ye push etmelidir.**

---

### C2. MQTT `AUTH_TAG` (8-Byte HMAC) Kullanımı GW Topic'lerinde Muğlak
* **Nerede?** Sürüm Notları & Bölüm 2 Adım 4 vs. Bölüm 6, 7, 8, 9.
* **Çelişki:**
  * `SET_CLOUD_CONFIG (0x06)` ile GW'ye 32-byte `deviceSecret` ("`AUTH_TAG` HMAC anahtarı") ve `sessionEpoch` yazılıyor; Sürüm Notlarında da *"MQTT kanalı TLS + AUTH_TAG ile zaten güvenlidir"* deniyor.
  * Ancak Kilit Protokolü v2.20'de binary frame taşıyan `onloi/v1/d/{id}/cmd` sisteminden farklı olarak, GW protokolünde tüm MQTT mesajları `/gateway/{id}/command` ve `/gateway/{id}/notify` üzerinde **JSON** formatındadır ve Bölüm 6, 7, 8'deki hiçbir JSON şemasında `auth_tag` alanı yoktur.
  * Ayrıca `/command` içindeki `"command": "4F020440..."` hex string'inin sonunda v2.20'deki gibi `PAYLOAD_LEN` dışı 8-byte `AUTH_TAG` olup olmadığı belirtilmemiştir (`v2.20 Adım 42`'de `GET_FIRMWARE_INFO` sunucudan GW'ye `onloi/v1/d/{gwId}/cmd` topic'inden `AUTH_TAG` ile gelirken, GW v1.4'te topic `/gateway/{gwId}/...` olarak tanımlıdır).
* **Sorulacak Karar (Sunucu Ekibine):**
  1. GW hangi topic ailesini kullanacak? Sadece `/gateway/{gwId}/...` JSON topic'lerini mi, yoksa kendi OTA/yönetimi için `onloi/v1/d/{gwId}/...` binary topic'lerini de mi?
  2. `/gateway/{gwId}/command` ve `/gateway/{gwId}/sub_ota` içindeki `command` hex frame'inin sonunda 8-byte `AUTH_TAG` var mı, yok mu (`SOF..CRC16` mi, `SOF..CRC16..AUTH_TAG` mi)?

---

### C3. OTA Topic ve Akış Çakışması (`/ota` vs `/sub_ota` ve İlerleme Bildirimi)
* **Nerede?** Bölüm 6.1, Bölüm 6.2.4 ve Bölüm 9.
* **Çelişki / Eksikler:**
  1. Bölüm 6.1'de `/gateway/{device_id}/ota` topic'i hem GW hem alt cihaz OTA'sı için listelenmişken, Bölüm 6.2.4'te alt cihaz OTA'sı için ayrıca `/gateway/{device_id}/sub_ota` tanımlanmıştır. Bölüm 9 Adım 3'te ise hangi MQTT topic'inin kullanıldığı yazmamaktadır.
  2. `/sub_ota` JSON örneğinde `"requestId"` alanı yokken, `/sub_ota/ack` JSON yanıtında `"requestId": 12304` alanı vardır (GW bunu içerdeki `0x53` binary payload'ından parse etmek zorundadır).
  3. `/command` JSON şeması için Bölüm 6.1'de `service_uuid` ve `char_uuid` korunur denirken, Bölüm 8 Adım 1'deki `/command` örneğinde bu alanlar kaldırılıp `targetDeviceId` eklenmiştir (hangilerinin zorunlu/opsiyonel olduğu netleştirilmelidir).
  4. **BLE-only Alt Cihazda `FIRMWARE_STATUS (0x39)` Üreticisi:** GW HTTPS'ten imajı indirirken (`DOWNLOADING`), doğrularken (`BLE_SUB_IMAGE_READY`) ve BLE'den chunk atarken alt cihaz henüz kendi kendine `0x39` üretmeyebilir (özellikle ESP32 indirme aşamasında). Hangi aşamada `FIRMWARE_STATUS` frame'ini GW'nin sentetik olarak üretip sunucuya basacağı, hangi aşamada alt cihazdan gelen `0x39`'u ileteceği netleştirilmelidir.

---

## Ekiplerden Yanıt Beklenen Özet Teyit Listesi (Checklist)

Sunucu, Mobil App ve Alt Cihaz ekiplerinin aşağıdaki tabloyu "Evet / Hayır / Gerçek Değer" şeklinde doldurması entegrasyonu tek seferde kilitleyecektir:

| # | Soru / Parametre | Hedef Ekip | GW Mevcut Kabulü | Karşı Ekip Teyidi |
| :- | :--- | :--- | :--- | :--- |
| **1** | `SESSION_INIT (0x70)` `ackProof` HMAC anahtarı hangisi? (`localKey` mi, `sessionKey` mi?) | Alt Cihaz & Mobil | `localKey` | |
| **2** | HKDF `info` (`"onloi-gw-session-v1"`) uzunluğu `19` mu, null dahil `20` mi? | Alt Cihaz & Mobil | `19` | |
| **3** | `KEX_INIT (0x71)` HKDF `salt` (16B null-padded `deviceId` mi?) ve `info` (`"onloi-gw-session-v1"` var mı?) | Alt Cihaz & Mobil | `salt=deviceId[16]`, `info="onloi-gw-session-v1" (19)` | |
| **4** | 12-byte GCM Nonce (`derive_nonce`) byte dizilimi nedir? | Alt Cihaz & Mobil | `connNonce[0..7] \|\| 0x0000 \|\| BE16(seq)` | |
| **5** | `SESSION_INIT` sonrası şifreli payload formatı: `ciphertext \|\| tag(16)` mi, `nonce(12) \|\| ciphertext \|\| tag(16)` mi? GCM AAD var mı? | Alt Cihaz & Mobil | `ciphertext \|\| tag(16)` (Açık nonce yok, `AAD = boş`) | |
| **6** | `0 byte` plaintext olan komut/cevaplar şifreli oturumda `16 byte tag` olarak mı gidiyor? | Alt Cihaz & Mobil | Evet (`PAYLOAD_LEN = 16`) | |
| **7** | `KEY_DELIVER (0x72)` `ROTATE (0x02)` modunda GCM IV olarak payload içindeki `nonce[12]` mi kullanılıyor? | Alt Cihaz & Mobil | Payload içindeki açık `nonce[12]` | |
| **8** | Alt cihazda gelen (`rx_seq`) ve giden (`tx_seq`) sayaçları ayrı mı? Event'e dönen aynı `SEQ`'li `RESPONSE` replay'den muaf mı? | Alt Cihaz | Ayrı sayaç (`local_seq` / `last_remote_seq`) | |
| **9** | Alt cihaz BLE Advertising formatı: `0xFF` Manufacturer Data (`"OK"+code+claimed`) mı, `0x16` Service Data (`0xFFF0`) mı? | Alt Cihaz & Mobil | İkisi de desteklenmeli / netleştirilmeli | |
| **10** | GW Onboarding'de `SET_CLOUD_CONFIG (0x06)`, `GET_SSIDS` cevabı ve `CONNECT_WIFI` şifreli mi, düz mü? | Mobil App | Netleştirilmeli | |
| **11** | Telefonda claim edilen cihazların `localKey`'ini sunucu GW'ye `/subkey_sync` ile otomatik push ediyor mu? (GW HTTPS GET atamaz) | Sunucu | `/subkey_sync` (MQTT push) | |
| **12** | `/gateway/{id}/command` ve `/sub_ota` içindeki `command` hex'inde 8-byte `AUTH_TAG` var mı? GW sadece `/gateway/{id}/...` topic'lerini mi kullanıyor? | Sunucu | Netleştirilmeli | |
| **13** | GW kendi OTA'sı için `/gateway/{id}/ota`, alt cihaz OTA'sı için `/gateway/{id}/sub_ota` mı kullanılıyor? | Sunucu | `/ota` (GW) ve `/sub_ota` (Alt Cihaz) | |
