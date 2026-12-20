# Onloi BLE Gateway Protokolü v1.5 & Alt Cihaz (v2.21) Mimari Revizyon Spesifikasyonu

> [!IMPORTANT]
> **Bağımsız 3. Agent Denetimi & Mimari Dondurma (Design Freeze) Dokümanı**
>
> - **Amaç:** Kodlamaya geçmeden önce **güvenlik**, **BLE gömülü sistem (ESP32-C6 / ESP32 / STM32)** ve **dağıtık IoT mimarisi** açısından bağımsız 3. bir agent tarafından çapraz denetim yapılması ve mimarinin hatasız dondurulması.
> - **Kapsam:** ESP32-C6 Smart Gateway (`OG0610`), BLE Alt Cihazlar (ESP32 veya ESP32+STM32 kilit/sensörler: `OK0110`, `OK0310`, `OK0312`, `OK0313`), Mobil Uygulama (iOS / Android) ve Onloi / BYOC Bulut Sunucusu.
> - **Mevcut Durum:** Protokolü değiştirme yetkisi mevcuttur; **henüz hiçbir firmware dosyasında değişiklik yapılmamıştır.**
> - **Kaynaklar:** Bu doküman; (1) `Onloi_BLE_Gateway_Protocol_v1_4.html`, `Onloi Protocol Documentation v2.20.html`, `Gateway_v1_4_Handoff_Plan.md` ve `Firmware v1.3.0+` kaynak kodu analizini, (2) 2. Agent'ın güvenlik/mimari bulgularını ve (3) 31-byte BLE PDU, BLE OTA ve kriptografik doğrulama iyileştirmelerini tek bir normatif spesifikasyonda birleştirir.

---

## 1. Yönetici Özeti: v1.4 / v2.20'den v1.5 / v2.21'e 12 Temel Revizyon

| # | Alan | Eski Durum (v1.4 / v2.20) | Tespit Edilen Kök Sorun / Zafiyet | Yeni Normatif Karar (v1.5 / v2.21) |
| :- | :--- | :--- | :--- | :--- |
| 1 | **Protokol Sürümü (`VER`)** | `VER = 0x02` | Kırıcı kripto ve header değişikliklerinin sahadaki eski frame'lerden ayırt edilememesi | `VER = 0x03`; uyumsuz sürümde `STATUS_UNSUPPORTED_VER (0x0B)` dönülür |
| 2 | **AES-GCM Nonce & Yön** | Tek `sessionKey`, `nonce = connNonce XOR SEQ`; `RESPONSE`, `REQUEST` ile aynı `SEQ`'i taşır | **P0 Kritiklikte Nonce Çakışması:** Aynı `(Key, IV)` tekrarı gizliliği ve GCM auth anahtarını sızdırır; paylaşımlı `last_seq` `REPLAY_DETECTED` üretir | HKDF ile **çift yönlü anahtar** (`key_c2d`, `key_d2c`), **yön baytlı deterministik IV** (`dir=0x01/0x02`), her pakette kendi yönünde kesin artan `tx_seq` (`0xFFFF` öncesi re-auth) |
| 3 | **Header Bütünlüğü & Korelasyon** | GCM `AAD = NULL`; boş payload'da tag zorunluluğu net değil; 8B `TIMESTAMP` | **P0 MITM Riski:** `STATUS` alanı açık metin (`0x01 -> 0x00`) değiştirilip CRC16 yeniden hesaplanabilir | **17-byte Header zorunlu GCM `AAD` (`aad_len = 17`)**, boş plaintext'te dahil **16B `authTag` zorunlu**; 8B zaman alanı `REF_SEQ (2B BE) + TIMESTAMP_MS (6B BE)` olarak bölünür (header boyutu yine **17B**) |
| 4 | **`SESSION_INIT (0x70)` Türetimi** | `localKey` yalnızca HMAC kanıtında; `info` uzunluğu `19` vs `20` çelişkili; X25519 zero-check yok | `localKey` oturum anahtarına girmiyor; transcript bağlaması eksik; düşük dereceli nokta kontrolü yok | `IKM = X25519(eph) \|\| localKey` (64B), `salt = SHA256(connNonce \|\| initEphPub \|\| devEphPub)`, `info = "onloi-gw-session-v2"` (**19B, NUL yok**), **RFC 7748 all-zero reddi** |
| 5 | **`KEX_INIT (0x71)` & Claim** | Kimliksiz ECDH; süresiz claim; `GET_SSIDS` yanıtı şifresiz | **P0 Claim Hijack & MITM:** Menzildeki herhangi biri sahipsiz cihaza `localKey` basabilir | **180 sn fiziksel eşleşme penceresi (`pairing_open=1`)** + QR etiketindeki **16B `setupSecret` (OOB)** ile bağlanmış ECDH + `kexNonce[8]` + `kexProof[16]`; `GET_SSIDS` dahil tüm kurulum şifreli |
| 6 | **Yönetici Yetki Ayrımı** | `localKey` tüm komutlara yetkili (GW ele geçerse kilit sıfırlanabilir) | GW fiziksel/yazılımsal olarak ele geçirildiğinde tüm kilitlerde `FACTORY_RESET`/`UNCLAIM`/`KEY_ROTATE` yetkisi | `UNCLAIM (0x73)`, `KEY_ROTATE (0x74)` ve uzaktan `FACTORY_RESET (0x50)` için **KMS imzalı `adminGrant[16]`** (`adminKey` GW'de veya App'te asla tutulmaz) |
| 7 | **Bağlantı & Güç Modeli** | 7/24 kalıcı BLE bağlantısı veya 15 sn kör idle disconnect | Pilli kilitlerin pili tükenir; tek slotlu cihazda telefon dışarıda kalır; ESP32-C6 (`MAX_CONNECTIONS=4`) 10+ cihazda tıkanır | **`power_class` duyarlı Hibrit On-Demand** + **`pending_uplink` wake-flag** + sınıf bazlı idle timeout + **3-slot GW LRU bağlantı havuzu** (1 GW ile 30+ pilli cihaz) |
| 8 | **31-Byte BLE Reklam & Gizlilik** | `v2.20` (`0xFFF0`) ile `GW v1.4` (`0x4F 0x4B`) çelişkili; NimBLE MAC tersliği | Aktif tarama / claim / random MAC eşleşmesi kırılıyor; `claimed` durumu ve uyanma sebebi tek reklamda yok | **Primary `ADV_IND` (tam 31/31B):** Flags + 128-bit UUID + 10B `"OK"` Mfg Data (`stateFlags`, `advEventSeq`, `batteryPct`, `idHint[3]`); **`SCAN_RSP`:** `0xFFF0` `deviceCode[6]` + Local Name |
| 9 | **Çoklu Peer, Dedupe & SLA** | Tüm `AUTHENTICATED` peer'lere aynı notify; çift açma ve belirsiz timeout | GW + App bağlıyken çift `PIN_ENTERED` cevabı ve retry kaynaklı çift `REMOTE_OPEN` | **`MAX_PEERS >= 2`**, `eventId (uint32 BE)` telemetri dedupe, `requestId` son-8 ring buffer idempotency, etkileşimli sorguda tek `primary` peer, **3.0 sn PIN/NFC yanıt bütçesi** |
| 10 | **Kimlik, Yönlendirme & MQTT** | `onloi/v1/d/...` + `/gateway/...` ikiliği; çift MAC topic; tek seferlik `online` | "GW online ≠ kilide ulaşabiliyor"; 90 sn sonra GW offline düşüyor; çift GW çakışıyor | **Tek kanonik `deviceId`**, **tek `/gateway/{gwId}/...` ailesi**, 30 sn Keep-Alive + 60 sn `/status` heartbeat + `/presence` erişilebilirlik + **`primary/backup` GW rolü** + kesin `/command/ack` hata kodları |
| 11 | **GATT Framing & BLE OTA** | Belirsiz `0x00` ayırıcı; OTA retransmit SEQ/MTU kuralı tanımsız; `BLE_STATUS_*` karışıklığı | `OFFLINE_LOG_BATCH` ve 67B+ yanıtlarda CRC/buffer bozulması; OTA tekrar gönderiminde nonce riski | **`SOF (0x4F) + PAYLOAD_LEN` stream reassembly (`MAX_PAYLOAD=1024`)**, `effectiveChunkSize <= ATT_MTU - 44`, **yeni `tx_seq` ile `nextExpectedOffset` retransmit**, STM32 UART sürecinde 180 sn oturum + `OTA_ERR_*` |
| 12 | **Üretim (Release) Sertleştirmesi** | `Ed25519` stub (`return true`), `TLS_INSECURE=y`, düz NVS, Wi-Fi boot NVS wipe bug'ı | Sahte OTA kabulü; MQTTS MITM; GW flash dump ile tüm key sızıntısı; 10 sn Wi-Fi gecikmesinde tüm ayarların silinmesi | Gerçek **Ed25519**, zorunlu **TLS CA (`esp_crt_bundle` + BYOC CA)**, **Flash Encryption + Secure Boot v2 + NVS Encryption**, boot NVS wipe bug'ının kaldırılması, `Software_Guide` güncellemesi |

---

## 2. Revize Frame Yapısı (`VER = 0x03`) ve GATT Reassembly

### 2.1 Sabit 17-Byte Header ve Frame Düzeni

> **Tasarım Avantajı:** Eski 8-byte `TIMESTAMP` alanı **`REF_SEQ (2B BE) + TIMESTAMP_MS (6B BE)`** olarak bölünmüştür. Böylece toplam header uzunluğu **17 byte olarak korunur** ve mevcut komut payload ofsetleri bozulmaz.

| Offset | Alan | Boyut | Tip | Açıklama |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `SOF` | `1B` | `uint8` | Sabit `0x4F` (`'O'`) — frame başlangıç işareti |
| `1` | `VER` | `1B` | `uint8` | Sabit `0x03` (GW v1.5 / Alt Cihaz v2.21) |
| `2` | `MSG_TYPE` | `1B` | `uint8` | `0x01=REQUEST`, `0x02=RESPONSE`, `0x03=EVENT`, `0x04=COMMAND`, `0x05=ACK` |
| `3` | `CMD` | `1B` | `uint8` | Komut veya event kodu (örn. `0x06`, `0x10..0x1A`, `0x40`, `0x50`, `0x70..0x7B`) |
| `4..5` | `SEQ` | `2B` | `uint16 BE` | **Gönderen yönün bağımsız monoton sayacı (`1..0xFFFE`).** Her giden pakette `+1` artar; hiçbir koşulda tekrar kullanılmaz |
| `6..7` | `PAYLOAD_LEN` | `2B` | `uint16 BE` | `N` — `PAYLOAD` alanının byte uzunluğu. `AUTHENTICATED` oturumda `N = pt_len + 16`; boş plaintext'te `N = 16` |
| `8` | `STATUS` | `1B` | `uint8` | `REQUEST`/`COMMAND`/`EVENT` için `0x00`; `RESPONSE`/`ACK` için sonuç/hata kodu |
| `9..10` | `REF_SEQ` | `2B` | `uint16 BE` | `RESPONSE (0x02)` ve `ACK (0x05)` paketlerinde yanıtlanan karşı taraf paketinin `SEQ` değeri; diğer mesaj tiplerinde `0x0000` |
| `11..16` | `TIMESTAMP_MS` | `6B` | `uint48 BE` | 48-bit Unix epoch milisaniye (MS 10889 yılına kadar taşmaz; saati senkron olmayan cihaz `0` yazar) |
| `17..17+N-1` | `PAYLOAD` | `N B` | `bytes` | Şifresiz el sıkışmada plaintext; `AUTHENTICATED` oturumda **`ciphertext[pt_len] \|\| authTag[16]`** (açık nonce taşınmaz) |
| `17+N..18+N` | `CRC16` | `2B` | `uint16 BE` | `CRC16-CCITT` (`poly=0x1021`, `init=0xFFFF`), offset `0`'dan `17+N-1`'e kadar |

**Yeni/Kritik `STATUS` Kodları (Önerilen Ekler):**
- `0x00`: `OK`
- `0x01`: `AUTH_FAILED`
- `0x02`: `REPLAY_DETECTED`
- `0x03`: `INVALID_FRAME`
- `0x04`: `BUSY`
- `0x0A`: `PAIRING_WINDOW_CLOSED` *(yeni — fiziksel claim penceresi kapalı)*
- `0x0B`: `UNSUPPORTED_VER` *(yeni — `VER != 0x03`)*
- `0x0C`: `ADMIN_GRANT_INVALID` *(yeni — eksik/süresi dolmuş/hatalı `adminGrant`)*
- `0x0D`: `REAUTH_REQUIRED` *(yeni — `tx_seq` `0xFFFE` sınırına ulaştı)*

### 2.2 Normatif GATT Parçalanma ve Stream Reassembly Kuralı

Eski `v2.17` dokümanındaki belirsiz *"20 byte'ı aşarsa `0x00` ayırıcı"* kuralı **tamamen kaldırılmıştır** (`OFFLINE_LOG_BATCH` gibi `250 × 13B` yükler ve `MTU=23` üzerindeki 67B+ yanıtlar için deterministik akış birleştirme zorunludur).

- **Maksimum Frame Boyutu:** `MAX_PAYLOAD = 1024` byte → maksimum toplam frame boyutu `19 + 1024 = 1043` byte (`rx_reasm_buf[1060]`).
- **Bağlantı Bazlı İzole Reassembly:** Hem GW Central RX hem Alt Cihaz Peripheral RX her `conn_handle` için ayrı bir durum tamponu tutar:
  1. Gelen byte'larda `SOF (0x4F)` aranır ve hizalanır (aradaki çöp byte'lar atılır).
  2. Tamponda en az `8` byte biriktiğinde `PAYLOAD_LEN = BE16(buf[6..7])` okunur.
  3. `VER != 0x03` veya `PAYLOAD_LEN > 1024` ise mevcut başlangıç byte'ı atılır, `SOF` yeniden senkronize edilir ve sayaç/log üretilir.
  4. Toplam `frame_len = 19 + PAYLOAD_LEN` byte tamamlandığında `CRC16` doğrulanır:
     - **Geçersizse:** tampon `buf[1..]` üzerinden kaydırılarak sonraki `SOF` aranır (bozuk paket düşürülür).
     - **Geçerliyse:** tam frame **kopyalanarak** FreeRTOS RX kuyruğuna (worker task'a) aktarılır — NimBLE callback task'ı ile command task arasında sıfır buffer yarışı (race condition) sağlanır.
- **Parça Arası Zaman Aşımı:** Bir frame başladıktan sonra sonraki parça **`1500 ms`** içinde gelmezse yarım tampon sıfırlanır.

---

## 3. Kriptografik Mimari (P0.1 – P0.5 Çözümleri)

> [!WARNING]
> **Kodlama Kuralı:** `Software_Guide/crypto_manager/crypto_manager.c` içindeki `esp_fill_random()` tabanlı sahte X25519 / HKDF ve her iki `crypto_manager.c` içindeki `return true;` Ed25519 stub'ı üretim öncesi **zorunlu olarak** kaldırılmalıdır.

### 3.1 Claim / İlk Kurulum (`KEX_INIT 0x71`, `KEY_DELIVER 0x72`, `SET_CLOUD_CONFIG 0x06`)

1. **Fiziksel Claim Penceresi:** Cihaz yalnızca ilk fabrika açılışında veya fiziksel buton / tuş kombinasyonuyla **`180 sn`** boyunca claim kabul eder (`stateFlags.pairing_open = 1`). Pencere kapalıyken gelen `KEX_INIT` `STATUS_PAIRING_WINDOW_CLOSED (0x0A)` ile reddedilir.
2. **Fabrika OOB Sırrı (`setupSecret[16]`):** Üretimde CSPRNG ile cihaz NVS'ine yazılan 128-bit benzersiz sır; cihaz etiketindeki QR kodda bulunur:
   ```text
   onloi://pair?d=<deviceId>&c=<deviceCode>&s=<base64url(setupSecret[16])>
   ```
3. **`KEX_INIT (0x71)` El Sıkışma Akışı:**
   - **İstek (`MSG_TYPE=0x01`, `40B` plaintext):** `initEphPub[32] || kexNonce[8]`
   - **X25519 Doğrulaması:** `shared = X25519(myEphPriv, peerEphPub)` hesaplanır. **RFC 7748 kuralı gereği `shared` 32 byte `0x00` ise (low-order point) el sıkışma derhal reddedilir.**
   - **Anahtar Türetimi (Tam Transcript + OOB Sırrı):**
     - `IKM = shared[32] || setupSecret[16]` (`48B`)
     - `salt = SHA256(kexNonce[8] || initEphPub[32] || devEphPub[32] || deviceId_ascii[16])` (`32B`)
     - `OKM[64] = HKDF-SHA256(IKM, salt, info="onloi-kex-session-v2" [20B, NUL yok], L=64)`
     - `kex_c2d = OKM[0..31]` (App/GW → Cihaz), `kex_d2c = OKM[32..63]` (Cihaz → App/GW)
   - **Yanıt (`MSG_TYPE=0x02`, `72B` plaintext):** `devEphPub[32] || deviceId[16] || deviceCode[8] || kexProof[16]`
     - `kexProof = HMAC-SHA256(setupSecret, "kex-ack" || devEphPub[32] || initEphPub[32] || kexNonce[8])[0:16]`
   - **Şifreli Kurulum Zorunluluğu:** `KEX_INIT` sonrası gelen **`GET_SSIDS (0x03)` yanıtı dahil** `KEY_DELIVER (0x72)` ve `SET_CLOUD_CONFIG (0x06)` mesajlarının tamamı `(kex_c2d, kex_d2c, kexNonce)` oturum anahtarlarıyla ve Bölüm 3.3'teki **AAD'li standart formatla** taşınır.
   - *(GW Onboarding dahil aynı kural geçerlidir; telefon GW'nin QR etiketindeki `setupSecret` ile `KEX_INIT` yapar.)*

### 3.2 Normal Oturum Açma (`SESSION_INIT 0x70`)

`claimed` durumundaki alt cihaza bağlanan GW veya Mobil App yeni bir oturum başlatır:

```mermaid
sequenceDiagram
    participant I as "Initiator (GW veya Mobil App)"
    participant D as "Alt Cihaz (Kilit)"
    I->>D: "SESSION_INIT REQ (0x70, VER=0x03): initEphPub[32] || connNonce[8] || initProof[16]"
    Note over D: "initProof doğrula (localKey) + X25519 all-zero kontrolü"
    Note over D: "IKM = shared[32] || localKey[32], salt = SHA256(connNonce || initEphPub || devEphPub)"
    Note over D: "OKM[64] = HKDF(IKM, salt, info='onloi-gw-session-v2' [19B]) -> key_c2d, key_d2c"
    D-->>I: "SESSION_INIT RESP (0x70, REF_SEQ): devEphPub[32] || ackProof[16]"
    Note over I: "ackProof doğrula (localKey) + X25519 all-zero + key_c2d/key_d2c türet"
    Note over I,D: "tx_seq = 0, last_rx_seq = 0 — ilk şifreli paket SEQ = 1"
    I->>D: "COMMAND/REQ (SEQ=1, key_c2d, dir=0x01, AAD=header[0..16], ct||tag[16])"
    D-->>I: "RESPONSE (SEQ=1, REF_SEQ=1, key_d2c, dir=0x02, AAD=header[0..16], ct||tag[16])"
```

- **`initProof` (`16B`):** `HMAC-SHA256(localKey[32], "sess-init" || initEphPub[32] || connNonce[8])[0:16]` *(alt cihazın CPU harcamadan yetkisiz isteği erken düşürmesini sağlar)*
- **`IKM` (`64B`):** `shared[32] || localKey[32]` *(X25519 all-zero kontrolü zorunlu)*
- **`salt` (`32B`):** `SHA256(connNonce[8] || initEphPub[32] || devEphPub[32])`
- **`info` (`19B`, NUL sonlandırıcı YOK):** `"onloi-gw-session-v2"`
- **Çıktı (`OKM`, `64B`):**
  - `key_c2d = OKM[0..31]` (Initiator → Alt Cihaz)
  - `key_d2c = OKM[32..63]` (Alt Cihaz → Initiator)
- **`ackProof` (`16B`):** `HMAC-SHA256(localKey[32], "sess-ack" || devEphPub[32] || initEphPub[32] || connNonce[8])[0:16]` *(kararlaştırılan gibi `localKey` kullanılır, `sessionKey` değil)*
- **`SESSION_INIT` Sayaç Sıfırlama:** El sıkışma tamamlanınca her iki tarafta `tx_seq = 0` ve `last_rx_seq = 0` atanır; ilk şifreli frame `SEQ = 1` ile başlar.

### 3.3 AES-256-GCM Frame Şifreleme, Yönlü IV, AAD ve Replay Kuralı

| Parametre | Initiator → Cihaz (`c2d`) | Cihaz → Initiator (`d2c`) |
| :--- | :--- | :--- |
| **AES-256 Anahtarı** | `key_c2d` (`OKM[0..31]`) | `key_d2c` (`OKM[32..63]`) |
| **Yön Baytı (`dir`)** | `0x01` | `0x02` |
| **12-Byte Deterministik IV** | `connNonce[0..7] \|\| 0x01 \|\| 0x00 \|\| BE16(frame.SEQ)` | `connNonce[0..7] \|\| 0x02 \|\| 0x00 \|\| BE16(frame.SEQ)` |
| **AAD** | `header[0..16]` (tam 17 byte, `PAYLOAD_LEN = pt_len + 16` yazılmış hali) | `header[0..16]` (tam 17 byte, `PAYLOAD_LEN = pt_len + 16` yazılmış hali) |
| **PAYLOAD Çıktısı** | `ciphertext[pt_len] \|\| authTag[16]` *(açık nonce yok)* | `ciphertext[pt_len] \|\| authTag[16]` *(açık nonce yok)* |
| **Boş Plaintext (`pt_len = 0`)** | `authTag[16]` (`PAYLOAD_LEN = 16` zorunlu) | `authTag[16]` (`PAYLOAD_LEN = 16` zorunlu) |

- **Kesin Monoton Replay Koruması (Wraparound YOK):**
  - Alıcı `frame.SEQ > last_rx_seq` (işaretsiz `uint16` karşılaştırması) kontrolü yapar; değilse frame **`STATUS_REPLAY_DETECTED (0x02)`** ile reddedilir ve GCM decrypt sonucundan önce drop edilir. *(Not: `last_rx_seq` yalnızca GCM tag doğrulaması **başarılı olduktan sonra** güncellenir; böylece saldırgan sahte yüksek `SEQ` ile oturumu kilitleyemez!)*
  - Gönderici `tx_seq == 0xFFFE` değerine ulaştığında başka şifreli paket göndermez; mevcut oturumu yenilemek için yeni `SESSION_INIT (0x70)` (`STATUS_REAUTH_REQUIRED = 0x0D`) başlatır.
- **2. Agent'ın 4 Teyit Sorusuna Nihai Yanıt Özeti:**
  - `ackProof` anahtarı: **`localKey`** (domain separation `"sess-ack"` ile).
  - HKDF `info` uzunluğu: **`19` byte** (NUL sonlandırıcı yok; `KEX_INIT` için `20` byte).
  - Payload formatı: **`ciphertext || tag[16]`**, **implicit yön baytlı IV**, **`AAD = header[0..16]`**.
  - Backend topic ailesi: **Tekil `/gateway/{gwId}/...` JSON ailesi** (`onloi/v1/d/...` kaldırılıyor).

### 3.4 Yönetici Komut Koruması (`adminGrant`) ve GW Ele Geçirilme Sınırı

Gateway birden çok kilidin `localKey` değerini sakladığı için ele geçirilen bir GW'nin yıkıcı yönetici işlemlerini yapamaması sağlanır:

- **Anahtar Ayrımı:** Sunucu KMS'te cihaz başına `adminKey[32] = HKDF-SHA256(setupSecret, deviceId, "onloi-admin-v2", 32)` üretir ve saklar. **`adminKey` asla Gateway'e veya Mobil App'e verilmez.**
- **Korumalı Komutlar:** `UNCLAIM (0x73)`, `KEY_ROTATE (0x74)` ve uzaktan `FACTORY_RESET (0x50)` payload'ı ek olarak yetki belgesi taşır:
  - `expiryUnixSec` (`4B uint32 BE`) + `adminGrant` (`16B`) *(veya saat senkronizasyonu olmayan pilli kilitler için bkz. Bölüm 11.6: monoton `adminCounter`)*
  - `adminGrant = HMAC-SHA256(adminKey, cmd[1B] || deviceId[16B] || keyVersion[4B BE] || expiryUnixSec[4B BE])[0:16]`
- **GW Hesaptan Çıkarma / Reset Politikası:** GW unclaim veya factory reset edildiğinde kendi NVS `subkey` tablosunu tamamen siler (`zeroize`); sunucu ise o GW'ye atanmış tüm alt cihazlar için otomatik **`key_rotate` iş emri** başlatır.

---

## 4. Birleşik 31-Byte BLE Advertising & Gizlilik Tasarımı

`v2.20` Bölüm 3 (`0xFFF0`) ve `GW v1.4` Bölüm 11.7 (`0x4F 0x4B`) arasındaki çelişki aşağıdaki tekil PDU düzeniyle giderilmiştir.

### 4.1 Primary Advertising PDU (`ADV_IND` — Tam 31 / 31 Byte)

| Offset | Uzunluk | AD Alanı | Byte Değeri / Yapı | Açıklama |
| :--- | :--- | :--- | :--- | :--- |
| `0..2` | `3B` | Flags | `02 01 06` | LE General Discoverable, BR/EDR Not Supported |
| `3..20` | `18B` | Complete 128-bit UUID | `11 07 9E CA DC 24 0E E5 A9 E0 93 F3 A3 B5 01 00 40 6E` | NUS UUID (`6E400001-...`) — iOS arka plan tarama filtresi korunur |
| `21..30` | `10B` | Manufacturer Specific Data | `09 FF 4F 4B <stateFlags> <advEventSeq> <batteryPct> <idHint[3]>` | Aşağıdaki alt alan tablosuna bakın |

**Manufacturer Specific Data Payload (`8B`, offset `23..30`):**

| Alt Offset | Alan | Boyut | Açıklama |
| :--- | :--- | :--- | :--- |
| `0..1` | `signature` | `2B` | Sabit `0x4F 0x4B` (`"OK"`) |
| `2` | `stateFlags` | `1B` | `bit0=claimed`, `bit1=pending_uplink`, `bit2=pairing_open`, `bit3..4=power_class` (`00=MAINS`, `01=BATTERY_CONN`, `10=BATTERY_SLEEPY`, `11=SENSOR_BEACON`), `bit5=low_battery`, `bit6..7=proto_ver` (`01=v1.5`) |
| `3` | `advEventSeq` | `1B` | Her yeni uplink olayında `+1` artan 8-bit sayaç (GW `backup` gecikmesi ve tekrar algılama için) |
| `4` | `batteryPct` | `1B` | `0..100` (`0xFF` = sabit besleme / bilinmiyor) |
| `5..7` | `idHint` | `3B` | `claimed == 1`: `HMAC-SHA256(localKey, "adv-id" \|\| advEventSeq)[0:3]` (gizlilik koruyan dinamik eşleştirme); `claimed == 0`: `SHA256(deviceId)[0:3]` |

> **Neden `idHint[3]`?** BLE Random MAC adres dönüşümlerinde veya iOS zero-MAC durumunda GW, cihazın açık `deviceId` bilgisini havaya yaymadan NVS'teki kayıtlı `localKey`'lerle `idHint` doğrulaması yaparak hedefi kesin olarak eşleştirebilir.

### 4.2 Scan Response PDU (`SCAN_RSP` — <= 31 Byte)

| Offset | Uzunluk | AD Alanı | Byte Değeri / Yapı | Açıklama |
| :--- | :--- | :--- | :--- | :--- |
| `0..9` | `10B` | Service Data (16-bit UUID `0xFFF0`) | `09 16 F0 FF <deviceCode[6]>` | `v2.20` Bölüm 3 tarama uyumu (örn. `"OK0312"`) |
| `10..10+L` | `2+N B` | Complete Local Name | `<1+N> 09 <LocalName>` | Örn. `OK0312_6044` (13B; toplam 23B ≤ 31B; maksimum 19 karakter isim sığar) |

### 4.3 NimBLE MAC Endianness Sınır Kuralı

- NimBLE `ble_addr_t.val[6]` bellekte **LSB-first (little-endian)** saklanır.
- JSON, MQTT, NVS ve log katmanlarının tamamında **büyük harf MSB-first** (`"AA:BB:CC:DD:EE:FF"`) + ayrı `addrType` (`0=PUBLIC`, `1=RANDOM`) zorunludur.
- Dönüşüm kod tabanında yalnızca iki tekil yardımcı fonksiyondan yapılır: `ble_addr_to_msb()` ve `msb_to_ble_addr()`. Ham `memcpy` yasaktır.

---

## 5. Hibrit Bağlantı, Güç Sınıfları ve GW 3-Slot LRU Bağlantı Havuzu

### 5.1 Güç Sınıflarına Göre Bağlantı Davranışı

| `power_class` | Kod | Örnek Cihaz | GW Bağlantı Stratejisi | Idle Timeout | Not |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `MAINS` | `00` | 12V Terminal / Röle | Slot boşsa bağlı kalabilir; slot gerekirse LRU ile bırakılır | Yok (slot baskısı yoksa) | `MAX_PEERS >= 2`, bağlıyken reklam açık |
| `BATTERY_CONN` | `01` | Düşük güçlü uyanık pilli kilit | **On-Demand:** `pending_uplink=1` veya `/command` / `/sub_ota` | Normal `20 sn` / Enroll `90 sn` / OTA `180 sn` | 1 GW ile 30+ pilli cihaz yönetilebilir |
| `BATTERY_SLEEPY` | `10` | Derin uykulu pilli kilit (STM32 uyandırmalı) | Komutlar `QUEUED` bekler; tuş/olay uyandırmasında (`pending_uplink=1`) GW `<200 ms` içinde bağlanır | Tüm kuyruk ve event'ler boşaldıktan sonra `5–20 sn` | Bağlantı açılınca önce uplink event'ler, sonra queued downlink'ler akar |
| `SENSOR_BEACON` | `11` | Kapı / Sıcaklık sensörü (P2 uzantısı) | **Bağlantısız (Connectionless):** sayaçlı/şifreli reklam telemetrisi | N/A | Pil ömrünü yıllar seviyesinde tutar |

### 5.2 GW 3-Slot LRU Havuzu ve Politika B Koruması

ESP32-C6 `CONFIG_BT_NIMBLE_MAX_CONNECTIONS = 4`: **1 slot** GW BLE Onboarding Peripheral rolüne ayrılır, kalan **3 slot** Central Bağlantı Havuzu olarak yönetilir.

```mermaid
flowchart TD
    A["Tetik: pending_uplink=1 veya /command"] --> B{"GW MQTT Bağlı mı?"}
    B -- "Hayır (>30 sn kopuk)" --> C["Tüm BLE bağlantılarını kapat ve bağlanmayı durdur (Yol B koruma)"]
    B -- "Evet" --> D{"Hedef cihaz bağlı mı?"}
    D -- "Evet" --> E["Mevcut AUTHENTICATED oturumu kullan"]
    D -- "Hayır" --> F{"3 Central slottan boş var mı?"}
    F -- "Evet" --> G["Bağlan + SESSION_INIT (0x70)"]
    F -- "Hayır" --> H{"Aktif cmd/enroll/OTA olmayan idle slot var mı?"}
    H -- "Evet" --> I["En eski idle bağlantıyı (LRU) kapat"]
    I --> G
    H -- "Hayır" --> J["Kısa bekleme kuyruğuna al veya /command/ack: busy dön"]
```

- **MQTT Kopukluk Koruması (Politika B):** GW'nin bulut MQTT bağlantısı **>30 saniye** kesik kalırsa GW tuttuğu tüm Central BLE bağlantılarını `ble_gap_terminate()` ile kapatır ve MQTT yeniden bağlanana kadar otomatik bağlanmayı askıya alır. Böylece tek bağlantılı bir kilitte dahi kullanıcının telefonu (Yol B) engelsiz bağlanabilir.

---

## 6. Çoklu Peer (`MAX_PEERS >= 2`), Dedupe ve Gecikme Bütçesi

1. **Çift Slot Zorunluluğu:** Yeni alt cihaz firmware'leri **`MAX_PEERS >= 2`** (1 GW + 1 Mobil App) destekler ve 1. peer bağlıyken reklamı sürdürür.
2. **Telemetri Tekilleştirme (`eventId`):** Her spontane `EVENT` (`LOCK_OPENED`, `LOCK_CLOSED`, `DOOR_POSITION`, `BOLT_STATE`, `HANDLE_EVENT`, `OFFLINE_LOG_BATCH`) alt cihaz tarafından üretilen monoton `eventId (uint32 BE)` taşır. Hem GW hem App aynı olayı sunucuya iletse dahi sunucu `(deviceId, eventId)` anahtarıyla tekilleştirir.
3. **Etkileşimli Sorgularda Tek Primary Peer (`PIN_ENTERED 0x12`, `NFC_SCANNED 0x13`, `TIME_SYNC 0x33`):**
   - Alt cihaz aynı anda iki peer'e birden sorgu **göndermez**.
   - Varsa `Mobil App` (veya en düşük gecikmeli son aktif peer) `primary` seçilir.
   - `1.5 sn` içinde cevap gelmezse bağlı ikinci peer'e failover yapılır.
   - Toplam **`3.0 sn`** içinde sunucu yanıtı gelmezse kilit yerel offline yetki tablosuna (veya kullanıcıya net `TIMEOUT` uyarısına) düşer.
4. **Komut Idempotency (`requestId`):** `REMOTE_OPEN (0x40)` ve `REMOTE_CLOSE (0x41)` gibi eylem komutlarında kilit RAM'de son **8 `requestId`** değerini tutar. GW timeout sanıp Yol B üzerinden aynı `requestId` ile tekrar gönderilen komut kapıyı ikinci kez açmaz; doğrudan `STATUS_OK` (önbelleklenmiş sonuç) döner.

---

## 7. Kanonik Kimlik, Atanmış GW ve Tekil MQTT Topic Mimarisi

### 7.1 Kanonik Kimlik ve Topic Sadeleştirmesi

- **Tek `deviceId` Biçimi:** Sistemde yalnızca sunucu/fabrika atamalı kanonik ASCII kimlik kullanılır (`^[A-Z0-9]{11,16}$`, örn. `40119203871`). İki noktalı/noktasız çift MAC topic üretimi ve eski `onloi/v1/d/{subId}/...` binary topic ailesi **v1.5'te tamamen kaldırılmıştır.**
- **Tek Topic Ailesi:** Tüm topic'ler `/gateway/{gwId}/...` önekini ve `QoS 1` kullanır (MQTTS zorunlu).

| Topic | Yön | Periyot / Tetik | İçerik / Görev |
| :--- | :--- | :--- | :--- |
| `/gateway/{gwId}/status` | GW → Sunucu | Bağlanınca + **her 60 sn** | `{"status":"online","version":"1.5.0","uptimeSec":...,"freeHeap":...,"activeBleConns":...}` (LWT: `offline`, `retain=true`; MQTT Keep-Alive: **30 sn**; Sunucu offline eşiği: **90 sn**) |
| `/gateway/{gwId}/presence` | GW → Sunucu | **Her 60 sn** + önemli değişimde | Menzildeki kayıtlı alt cihazlar: `targetDeviceId`, `mac`, `addrType`, `rssi`, `lastSeenSecAgo`, `batteryPct`, `powerClass`, `connected` |
| `/gateway/{gwId}/scan_report` | GW → Sunucu | Tarama (throttle'lı) | `mac` (MSB-first), `addrType`, `rssi`, `deviceCode`, `claimed`, `pairingOpen`, `powerClass`, `batteryPct`, `idHint` |
| `/gateway/{gwId}/subkey_sync` (+ `/ack`) | Sunucu ↔ GW | Claim / Rotasyon / Boot | `localKey`, `keyVersion`, `mac`, `addrType`, `powerClass`, **`role: "primary" \| "backup"`** |
| `/gateway/{gwId}/command` | Sunucu → GW | İhtiyaçta | Plaintext `VER=0x03` Onloi frame hex + `targetDeviceId`, `requestId`, `mac`, `addrType`, `ttlSec` |
| `/gateway/{gwId}/command/ack` | GW → Sunucu | **BLE işlemi bitince** | `requestId`, `targetDeviceId`, `result`: `"ok" \| "ble_unreachable" \| "auth_failed" \| "busy" \| "timeout" \| "key_not_found" \| "queued_for_wakeup"` |
| `/gateway/{gwId}/notify` | GW → Sunucu | Her çözülen BLE frame | `targetDeviceId`, `requestId` (varsa), `eventId` (varsa), `seq`, `refSeq`, `cmd`, `status`, `decrypted_data` (plaintext `VER=0x03` frame hex) |
| `/gateway/{gwId}/device_claim` (+ `/ack`) | Sunucu ↔ GW | İhtiyaçta | `setupSecret` destekli `KEX_INIT (0x71)` + `KEY_DELIVER (0x72)` akışı |
| `/gateway/{gwId}/device_unclaim` (+ `/ack`) | Sunucu ↔ GW | İhtiyaçta | `adminGrant` taşıyan `UNCLAIM (0x73)` |
| `/gateway/{gwId}/key_rotate` (+ `/ack`) | Sunucu ↔ GW | İhtiyaçta | `adminGrant` taşıyan `KEY_ROTATE (0x74)` |
| `/gateway/{gwId}/ota` & `/sub_ota` (+ `/ack`) | Sunucu ↔ GW | İhtiyaçta | GW HTTPS OTA veya alt cihaz BLE OTA (`firmwareTarget`: `0x03`=ESP32, `0x04`=STM32) |
| `/gateway/{gwId}/local_key` | GW → Sunucu | Onboarding sonrası | GW kendi `localKey` / `keyVersion` senkronu |

### 7.2 Atanmış GW (`primary` / `backup`) ve Yönlendirme Kuralı

- **Çift GW Çarpışma Önleme:** Aynı alt cihaz birden çok GW'nin menzilindeyse sunucu `subkey_sync` ile yalnızca birine `role: "primary"`, diğerine `role: "backup"` atar.
  - `pending_uplink = 1` reklamına `primary` GW **`0 ms`** gecikmeyle bağlanır.
  - `backup` GW aynı `advEventSeq` **`1500 ms`** boyunca sönmeden kalırsa (yani `primary` GW düşmüş veya menzil dışıysa) devreye girer.
- **Yol A vs Yol B Kararı:** Sunucu ve App yönlendirme kararını yalnızca GW `status == online` olmasına değil, **`/presence`** tablosuna ve **`/command/ack`** sonucuna göre verir. `"ble_unreachable"` döndüğü anda App beklemeden Yol B'ye (doğrudan telefon BLE'si) düşer; telefon kilidin yanındaysa `BLE-first` politikası seçilebilir.

---

## 8. BLE OTA (`0x78 – 0x7B`) v1.5 / v2.21 Tamamlamaları

1. **Kesin Chunk Boyutu Formülü:**
   - Sabit ek yük = `3B (ATT Write Header) + 17B (v1.5 Header) + 6B (offset[4] + dataLen[2]) + 16B (GCM Tag) + 2B (CRC16)` = **`44 byte`**.
   - Formül: `effectiveChunkSize = min(proposedChunkSize, devMaxChunkSize, ATT_MTU - 44)`
     - `ATT_MTU = 247` → maksimum tek-paket `dataLen = 203B`
     - `ATT_MTU = 512` → maksimum tek-paket `dataLen = 468B`
2. **Windowed ACK ve Yeni-`TX_SEQ` Retransmit Kuralı:**
   - Her penceredeki 1..15. parçalar `MSG_TYPE = COMMAND (0x04)` (Write Without Response), 16. parça ve son parça `MSG_TYPE = REQUEST (0x01)` (Write With Response → Notify `RESPONSE`: `nextExpectedOffset` `uint32 BE`) ile gönderilir.
   - Aradaki bir parça düşerse alt cihaz sıra dışı `offset`'li parçaları flash'a yazmadan atar (**ancak başarılı GCM doğrulaması sonrası `last_rx_seq` sayacını günceller**) ve `REQUEST` geldiğinde ilk eksik ofseti `nextExpectedOffset` olarak bildirir.
   - Gönderici eksik ofsetten tekrar gönderirken **eski `SEQ` numaralarını kesinlikle tekrar kullanmaz; her zaman yeni artan `++tx_seq` kullanır.**
3. **Çift Çip (`unitTarget = 0x02`, STM32 UART) Dayanıklılığı:**
   - `BLE_OTA_FINISH (0x7A)` sonrası GW idle timeout'u **`180 sn`** olarak korur.
   - `FIRMWARE_STATUS (0x39)` hata alanlarında yalnızca standart `OTA_ERR_*` (`0x00..0x11`) kodları kullanılır (`BLE_STATUS_*` karıştırılmaz).
   - UART aktarımı sürerken BLE bağlantısı koparsa alt cihaz nihai sonucu NVS'te saklar ve sonraki uyanışta (`pending_uplink = 1`) raporlar.

---

## 9. Mevcut Smart Gateway Firmware Bug ve Sertleştirme Listesi

Kodlama onayından sonra giderilecek, mevcut kodda doğrulanmış dosya/satır bazlı maddeler:

| # | Dosya ve Satır | Sorun | Hedef Düzeltme |
| :- | :--- | :--- | :--- |
| 1 | `ble_manager.c:478, 833`, `mqtt_manager.c:1577` | NimBLE MAC byte sırası ters kopyalanıyor; `scan_report`'ta `addr_type` eksik | `ble_addr_to_msb()` / `msb_to_ble_addr()` sınır fonksiyonları + `addrType` |
| 2 | `ble_manager.c:626-637` | Parçalı notification RX reassembly yok; NimBLE callback ↔ worker race | `rx_reasm_buf[1060]` (`SOF + PAYLOAD_LEN` + 1500 ms timeout) + FreeRTOS kuyruk kopyası |
| 3 | `ble_manager.c:646, 682, 1095, 1150-1163` | Paylaşımlı `last_seq` çakışması; `REQ`/`ACK` decrypt edilmiyor; downlink `RESP` 8 sn blokaj | Bağımsız yön `tx_seq` + `REF_SEQ`; `AAD=header[0..16]`; `RESP` beklemesiz gönderim |
| 4 | `ble_manager.c:2022-2065`, `mqtt_manager.c:828-840, 928` | 15 sn agresif idle disconnect; tek seferlik `online` publish; erken `ACK COMPLETED` | Güç sınıfı/LRU havuzu; 30 sn Keep-Alive + 60 sn `/status` + `/presence`; gerçek `/command/ack` |
| 5 | `config_manager.c:200-230` | MAC-anahtarlı NVS `subkey` (sıfır/değişen MAC'te kayıt ezilmesi) | Sabit slot dizini (`subk_00..subk_31`) + birincil `deviceId` indeksi |
| 6 | `main.c:415-423`, `wifi_manager.c:33-40` | **Kritik:** Açılışta 10 sn Wi-Fi gecikmesinde `config_manager_reset()` tüm NVS'yi siliyor; 5 deneme sonrası Wi-Fi duruyor | Otomatik NVS silme tamamen kaldırılır; exponential backoff (`1s..60s`) ile süresiz reconnect |
| 7 | `mqtt_manager.c:394-406, 1074-1086`, `ble_server.c:594-609` | Tüm reset komutları factory reset'e gidiyor | `WIFI_RESET`, `SERVER_DISCONNECT`, `UNCLAIM (0x73)`, `FACTORY_RESET (0x50)` kesin ayrımı |
| 8 | `ble_server.c:385`, `main.c:373-413`, `mqtt_manager.c:1727` | `GET_SSIDS` şifresiz; eski hardcoded claim/broker kalıntıları; TLS sadece `port==8883` ile açılıyor | `KEX_INIT` sonrası tüm frame'ler şifreli; `mqtt_flags & 0x01` / `mqtts://` kontrolü; kalıntı temizliği |
| 9 | `crypto_manager.c:165, 289` & `Software_Guide/crypto_manager/crypto_manager.c` | X25519 all-zero kontrolü yok; `Ed25519` stub (`return true`); `Software_Guide` içinde sahte RNG X25519/HKDF | All-zero kontrolü, gerçek Ed25519 doğrulama ve `Software_Guide` paketinin gerçek kodla yenilenmesi |
| 10 | `sdkconfig.defaults:1-2` | `CONFIG_ESP_TLS_INSECURE=y` ve `SKIP_SERVER_CERT_VERIFY=y` açık; Flash/NVS şifreleme kapalı | `esp_crt_bundle` + BYOC özel CA desteği; Release profilinde **Flash Encryption + Secure Boot v2 + NVS Encryption** |
| 11 | `ble_manager.c:1646-1844`, `ota_manager.c:690` | `FIRMWARE_STATUS`'ta `BLE_STATUS_*` kullanımı; `sk.mac` sıfırsa `sub_mac` fallback eksik | `OTA_ERR_*` eşlemesi; STM32 UART sürecinde 180 sn oturum; `sub_mac` fallback |

---

## 10. Önerilen 4 Fazlı Uygulama ve Doğrulama Yol Haritası

> Not: Hiçbir faza **3. agent denetimi tamamlanıp kullanıcı açık onay vermeden** başlanmayacaktır.

- **Faz 1 — Çekirdek Kripto & Frame v3 (`VER=0x03`):** `REF_SEQ` header bölünmesi, `AAD=header[0..16]`, çift yönlü anahtar/IV, `SESSION_INIT`/`KEX_INIT` (`setupSecret`, `localKey`, all-zero check), `adminGrant`, gerçek Ed25519 + RFC/NIST test vektörleri ve negatif tamper/replay testleri.
- **Faz 2 — BLE Reklam, Reassembly & 3-Slot LRU Havuz:** Birleşik 31B `ADV_IND` + `SCAN_RSP`, `ble_addr_to_msb()`, slot tabanlı NVS `subkey`, `idHint` + `pending_uplink` wake-flag tarama/bağlantı, stream reassembly ve MQTT >30 sn kopukluk koruması.
- **Faz 3 — Tekil MQTT, Dayanıklılık & TLS Sertleştirme:** `/gateway/{gwId}/...` tekil ailesi, 60 sn `/status` heartbeat, `/presence`, `primary/backup` rol koordinasyonu, Wi-Fi boot NVS wipe bug'ının kaldırılması, reset ayrımı, `GET_SSIDS` şifrelemesi, zorunlu TLS sertifika doğrulaması ve Release Flash/NVS Encryption profili.
- **Faz 4 — BLE OTA (`0x78–0x7B`) & `Software_Guide`:** `ATT_MTU - 44` dinamik chunk, yeni-`tx_seq` windowed ACK retransmit, STM32 UART 180 sn oturum/NVS rapor kurtarma, `OTA_ERR_*` eşlemesi ve `Software_Guide` kripto paketinin güncellenmesi.

---

## 11. Bağımsız 3. Agent Denetimi İçin 6 Odak Soru (Checklist)

3. Agent'ın özellikle aşağıdaki 6 noktada güvenlik açığı, yarış koşulu veya gömülü sistem darboğazı araması beklenmektedir:

1. **Frame v3 & Nonce Güvenliği:** `VER=0x03` 17-byte header (`SEQ` bağımsız monoton yön sayacı + `REF_SEQ[2]` + `TIMESTAMP_MS[6]`) + çift yönlü anahtar + `dir` baytlı implicit IV + `AAD=header[0..16]` kurgusunda herhangi bir AES-GCM nonce tekrarı, replay veya yanıt-kaydırma (response-misbinding) açığı kalıyor mu?
2. **El Sıkışma Güvenliği:** `KEX_INIT (0x71)` (QR `setupSecret[16]` OOB + 180 sn pencere) ve `SESSION_INIT (0x70)` (`IKM = ECDH || localKey` + transcript `SHA256` salt + `initProof`/`ackProof`) protokollerinde aktif MITM, reflection veya Key-Compromise Impersonation (KCI) riski var mı?
3. **31-Byte Reklam & `idHint[3]` Çakışması:** Primary `ADV_IND` içindeki 3-byte `idHint = HMAC(localKey, "adv-id" || advEventSeq)[0:3]` için 30+ cihazlı bir kurulumda yanlış pozitif bağlantı (false-positive connect) olasılığı, pil maliyeti veya izlenebilirlik/gizlilik yan etkisi kabul edilebilir mi?
4. **Çift GW & LRU Thundering Herd:** `primary` (`0 ms`) / `backup` (`1500 ms`) GW zamanlaması ve ESP32-C6'nın 3-slot LRU bağlantı havuzunda aynı anda 4–6 pilli kilidin uyanması (ör. bina elektrik kesintisi dönüşü) durumunda açlık (starvation) veya BLE/Wi-Fi radyo koeksistans sorunu yaşanır mı?
5. **`MAX_PEERS = 2` Yarış Koşulları:** GW ve Mobil App aynı anda bağlıyken `PIN_ENTERED` (`primary` 1.5 sn → failover → 3.0 sn SLA) ve `REMOTE_OPEN` (`requestId` son-8 ring buffer) akışlarında çift işlem veya kilitlenme yaratabilecek gözden kaçan kenar durum var mı?
6. **`adminGrant` Saat Kayması Problemi *(Kritik İnceleme)*:** Pili bitip değişmiş veya henüz `TIME_SYNC (0x33)` almamış bir alt kilitte `expiryUnixSec` (`TIMESTAMP`) doğrulanamayacaktır. `adminGrant` içinde `expiryUnixSec` yerine **NVS'te tutulan monoton `adminCounter (uint32 BE)` + `keyVersion`** (veya `SESSION_INIT` `connNonce` bağlı grant) kullanılması daha güvenli ve saha dostu olmaz mı?
