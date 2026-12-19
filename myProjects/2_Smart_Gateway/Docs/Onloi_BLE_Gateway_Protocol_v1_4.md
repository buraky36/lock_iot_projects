# Onloi BLE Gateway Protokolü

**Developer Referans Dökümantasyonu · v1.4 · 17.11.2026**

---

## İçindekiler

1. [Genel Mimari ve Bileşenler](#sec-arch)
2. [BLE İletişim/Güvenlik Yöntemleri — Karşılaştırma ve Seçim Gerekçesi](#sec-security-compare)
3. [GW Kurulumu (Onboarding)](#sec-onboarding)
4. [Alt Cihaz Ekleme — GW Üzerinden](#sec-add-via-gw)
5. [Alt Cihaz Ekleme — Doğrudan App Üzerinden](#sec-add-direct)
6. [Komut Yönlendirme Mantığı (Command Routing)](#sec-routing)
7. [MQTT Topic'lerinin Genişletilmesi](#sec-mqtt-topics)
8. [Telemetri Akışı (Alt Cihaz → GW → Sunucu)](#sec-telemetry)
9. [Sunucu/App → Alt Cihaz Komut Akışı](#sec-cmd-flow)
10. [Firmware Güncelleme (OTA) — ortak kurallar v2.20 + BLE OTA](#sec-ota)
11. [Güvenlik ve Kenar Durumlar](#sec-edge)
12. [Frame/Mesaj Formatı Referansı](#sec-frame-ref)
13. [Donanım Göstergeleri (LED)](#sec-led)
14. [Gömülü (Firmware) Taraf İçin Bağlantı ve Yetkilendirme Rehberi](#sec-firmware)

---

## Sürüm Notları

### v1.4 (17.11.2026) — Breaking

- **Kör relay kaldırıldı.** BLE oturum kriptografisi (SESSION_INIT, SEQ, AES-256-GCM) BLE bağlantısının sahibi olan GW (veya Yol B’de Mobil) tarafından yürütülür. Sunucu MQTT üzerinden düz (plaintext) v2.20 frame gönderir/alır; MQTT kanalı TLS + AUTH_TAG ile zaten güvenlidir.
- **/command:** sunucu plaintext Onloi frame hex gönderir. GW aktif SESSION_INIT yoksa kurar, sıradaki SEQ’i verir, sessionKey ile şifreler ve BLE’ye yazar.
- **/notify:** GW BLE frame’ini decrypt eder; sunucuya hem ham `data` hem `decrypted_data` (ve targetDeviceId) yayınlar.
- **Bağlantı sürekliliği:** GW, SESSION_INIT sonrası bağlantıyı hemen kapatmaz. Çok adımlı enroll (FP/NFC) ve spontane event’ler (PIN/NFC/DOOR/TIME_SYNC/OFFLINE_LOG) için AUTHENTICATED oturum açık tutulur.
- **subkey_sync:** Telefonda claim edilen alt cihazın localKey’i GW’ye sunucu tarafından senkronlanır.
- **BLE OTA:** Alt cihaz imaj aktarımı v2.20 `BLE_OTA_* (0x78–0x7B)` ile yapılır. `firmwareTarget 0x03`=alt ESP, `0x04`=alt STM.

### v1.3 (21.10.2026)

- Local-key modeli, kör relay (sunucu şifreler), SET_CLOUD_CONFIG, BYOC broker, OTA target 0x03 özeti.

---

<a id="sec-arch"></a>
## 1. Genel Mimari ve Bileşenler

Sistem dört bileşenden oluşur. Her biri farklı bir bağlantı/erişim kısıtına sahiptir ve bu kısıtlar, aşağıda tanımlanan güvenlik modelinin temel gerekçesidir.

- **Sunucu (Server/Backend)** — Kimlik/yetkilendirme, cihaz–hesap eşleşmesi ve **local key** dağıtımının tek gerçek kaynağı. MQTT broker'ı barındırır. Bu Onloi Cloud veya müşterinin kendi ortamı olabilir; hedef `SET_CLOUD_CONFIG` ile BLE'den yazılır, firmware'de sabit adres yoktur.
- **Gateway (GW)** — Wi-Fi ile internete çıkan, seçilen sunucuyla MQTT üzerinden haberleşen köprü cihaz. Etrafındaki BLE alt cihazlarını tarar, bağlanır, GATT read/write/notify yapar. Kendisi de ilk kurulumda mobil app ile BLE üzerinden eşleştirilir (Wi-Fi + cloud config).
- **Alt Cihazlar (Lock / Sensor / vb.)** — Sadece BLE ile çalışır, internete çıkamaz. GW üzerinden (relay) veya GW erişilemezse mobil app ile doğrudan BLE üzerinden yönetilir.
- **Mobil App** — Normal akışta Sunucu → MQTT → GW → BLE yolunu kullanır. GW çevrimdışıysa ve alt cihaz menzildeyse, kullanıcı fark etmeden doğrudan BLE'ye geçer (şeffaf fallback).

Aşağıdaki şema, veri yollarını ve her bağlantının hangi bölümde detaylandırıldığını gösterir:

```text
                              ┌────────────────────┐
                              │       SUNUCU        │
                              │  (Auth · Device DB  │
                              │   · local key store)│
                              └──────────┬─────────┘
                                 MQTT (TLS) │  HTTPS (TLS)
                        ┌───────────────────┼───────────────────┐
                        │                   │                   │
                 pub/sub topics      REST (claim, key      REST (login,
                 (bkz. Bölüm 6)       fetch, ota vb.)       key fetch vb.)
                        │                   │                   │
               ┌────────▼────────┐          │           ┌───────▼────────┐
               │     GATEWAY     │◄─────────┘           │   MOBİL APP    │
               │  (WiFi + BLE)   │                       │ (BLE + HTTPS)  │
               └───┬─────────┬───┘                       └───────┬────────┘
                   │         │                                   │
        BLE (relay)│         │ BLE (ilk kurulum,                 │
        local-key  │         │ WiFi provisioning,                │
        ile şifreli│         │ app-layer session)                │
                   │         └───────────────────────────────────┘
                   │              GW ↔ App (nadiren, örn. ayar değişimi)
                   ▼
        ┌───────────────────────┐        BLE doğrudan (GW erişilemezse)
        │   ALT CİHAZ(LAR)      │◄──────────────────────────────────────
        │  Lock / Sensor / vb.  │             local-key ile şifreli, app-layer
        │  (local key ile       │             session — GW ile birebir aynı
        │   authenticate olur)  │             protokol
        └───────────────────────┘
```

Kırmızı çizgi yok — dikkat edilmesi gereken nokta: **alt cihaza giden BLE bağlantısı hem GW'den hem mobil app'ten gelebilir** ve cihaz firmware'i bu iki kaynağı BLE seviyesinde ayırt etmez; sadece uygulama katmanındaki local-key doğrulamasına bakar (bkz. Bölüm 13).

---

<a id="sec-security-compare"></a>
## 1b. BLE İletişim/Güvenlik Yöntemleri — Karşılaştırma ve Seçim Gerekçesi

BLE'de iki taraf arasında veri alışverişini korumak için üç ana yaklaşım vardır. Aşağıda üçü de kısaca tanımlanır ve neden 3. yöntemin seçildiği gerekçelendirilir.

### 1. Native BLE Bonding / Pairing (SMP)

OS'un kendi Security Manager Protocol'ü ile bir Long Term Key (LTK) üretilip OS keystore'unda saklanır. Sonraki bağlantılar bu LTK ile otomatik şifrelenir.

- **Artı:** Hazır, test edilmiş, ekstra kod gerektirmez.
- **Eksi:** LTK OS keystore'unda kilitlidir (app erişemez, başka cihaza taşınamaz/paylaşılamaz); iOS/Android arasında davranış farkı vardır; sistem seviyesi pairing dialogları kullanıcı deneyimini bozar; bir cihazın aynı anda birden fazla "trusted" merkeze (GW + N telefon) bağlanması multi-bond slot yönetimi gerektirir ve bazı çip/stack'lerde sınırlıdır.

### 2. Şifresiz Düz BLE Bağlantısı (Plaintext GATT)

Pairing yok, şifreleme yok — tüm veri açık metin olarak GATT üzerinden akar.

- **Artı:** En basit, hiç kriptografi gerektirmez.
- **Eksi:** Menzildeki herhangi biri trafiği dinleyebilir ya da sahte komut enjekte edebilir — üretim ortamı için kabul edilemez.

### 3. Uygulama Katmanı (Application-Layer) Şifreleme — "Local Key" Modeli *(seçilen yöntem)*

Native BLE pairing/bonding hiç kullanılmaz. Bunun yerine cihaz ile client (GW veya telefon) arasında bir **local key** üretilip (ECDH ile) anlaşılır; tüm veri, düz (unbonded) bir GATT bağlantısı üzerinden AES ile uygulama katmanında şifrelenmiş biçimde taşınır. BLE'nin kendisi sadece bir taşıma kanalıdır.

### Neden 3. yöntemi seçtik?

- Aynı cihaza birden fazla yetkili taraf (GW + telefon(lar)) aynı anda erişebilmeli; key'in merkezi olarak sunucuda saklanıp dağıtılabilmesi gerekiyor — native bonding'de LTK'ya bu şekilde merkezi/paylaşılabilir erişim mümkün değil.
- GW üzerinden eklenen bir cihaza, telefonun **hiç fiziksel temas etmeden** (sunucudan key alarak) erişebilmesi gerekiyor — bu sadece app-layer modelle mümkün; native bonding'de LTK'yı GW'den telefona "devretmek" teknik olarak yapılamaz.
- iOS (CoreBluetooth) ve Android (BluetoothGatt) arasında native bonding API'leri farklı UX ve kısıtlamalara sahiptir; kendi protokolümüz iki platformda bire bir aynı davranışı garanti eder.
- Key rotasyonu, çoklu kullanıcı paylaşımı (device sharing), uzaktan yetki iptali gibi ihtiyaçlar native BLE'nin sağladığı esneklikten fazlasını gerektiriyor; kendi şifreleme protokolümüz bunu doğal olarak destekler.

| Yöntem | Key nerede saklanır | Çoklu-terminal desteği | Platform tutarlılığı | Kod yükü |
| :--- | :--- | :--- | :--- | :--- |
| Native Bonding (SMP) | OS keystore (cihaz başına kilitli) | Sınırlı / stack bağımlı | Düşük (iOS/Android farklı) | Yok (OS sağlar) |
| Plaintext GATT | — | Sınırsız (ama güvensiz) | Yüksek | Yok |
| **App-layer / Local Key** | Sunucu (merkezi) + cihaz + yetkili client'lar | **Sınırsız, merkezi yönetilir** | **Yüksek (bizim kodumuz)** | Orta (ECDH + AES katmanı) |

> **Not:** GW ile alt cihazların ayrı BLE peripheral'ları olması nedeniyle, GW için native bonding tercih edilseydi bile bu, app'in alt cihazlarla doğrudan BLE ilişkisini teknik olarak etkilemezdi (bond tabloları peripheral bazında bağımsızdır). Ancak proje genelinde **tek kod tabanı, tek güvenlik modeli** tutarlılığı için ECDH tabanlı app-layer model, sistemin her katmanında (GW kurulumu dahil) kullanılır.

---

<a id="sec-onboarding"></a>
## 2. GW Kurulumu (Onboarding)

GW'nin ilk kurulumu, sistemdeki **tek** güvenlik modeli olan app-layer/local-key yaklaşımıyla yapılır — native BLE bonding hiç kullanılmaz. GW henüz Wi-Fi'ye bağlı olmadığından sunucudan bir local key çekemez; bu yüzden mobil app ile GW arasında geçici bir oturum anahtarı, o anki BLE bağlantısı üzerinden **ephemeral ECDH** ile türetilir.

<a id="gw-step-1"></a>
### Adım 1: BLE Tarama — GW'yi Bul `[BLE]`

Kullanıcı "Gateway Ekle"ye basar. Mobil, GW'nin advertising verisini arar.

GW, kurulum modundayken (henüz claim edilmemiş) kendine özel bir Service UUID ile advertise eder:

```swift
// iOS
centralManager.scanForPeripherals(withServices: [CBUUID(string: "6E400101-B5A3-F393-E0A9-E50E24DCCA9E")])

// Android
scanner.startScan(listOf(ScanFilter.Builder()
    .setServiceUuid(ParcelUuid.fromString("6E400101-B5A3-F393-E0A9-E50E24DCCA9E"))
    .build()), settings, callback)
```

> **Not:** Advertising payload'ındaki manufacturer data içinde GW'nin `deviceCode`'u (model kodu, örn. `OKGWX1`) açık (şifresiz) biçimde ve 1 byte'lık `claimed` flag'i bulunur (bkz. Bölüm 11.7 / Bölüm 13). `deviceCode` bir modele ait olduğu için (tek bir cihaza özel değildir) açıkta taşınması bir gizlilik sorunu oluşturmaz; mobil, bağlanmadan **önce** bu koddan GW'nin adını/görselini gösterebilir. GW için bu flag 0x00 (unclaimed) olduğu sürece listede görünür.

---

<a id="gw-step-2"></a>
### Adım 2: BLE Bağlantı — GATT Keşfi `[BLE]`

Kullanıcı listeden GW'yi seçer. BLE bağlantısı kurulur — pairing/bonding YOK.

```text
1. connect(peripheralId)
2. discoverService("6E400101-B5A3-F393-E0A9-E50E24DCCA9E")
3. RX: "6E400102-..." → Mobil YAZAR
4. TX: "6E400103-..." → Mobil OKUR (notify aç)
5. TX karakteristiğine SUBSCRIBE
```

> **Not:** Bağlantı düz (unbonded) bir GATT bağlantısıdır. Bir sonraki adımda uygulama katmanı (Onloi binary frame + ECDH) başlar.

---

<a id="gw-step-3"></a>
### Adım 3: KEX_INIT — Ephemeral ECDH Anahtar Değişimi `[BLE Frame]`

GW henüz claim edilmemiş, dolayısıyla kalıcı bir local key'i yok. Mobil ve GW, bu bağlantıya özel geçici bir oturum anahtarı türetmek için X25519 ECDH yapar. Bu anahtar sadece Wi-Fi kimlik bilgilerini şifrelemek için kullanılır.

#### Mobil → GW (RX)

- **Yön:** Mobil → GW
- **CMD:** KEX_INIT `0x71`
- **MSG_TYPE:** REQUEST (`0x01`)

| Offset | Alan | Tip | Boyut | Açıklama |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `ephemeralPubKey` | bytes | 32 | Mobil'in bu bağlantıya özel X25519 public key'i |
| `32` | `role` | uint8 | 1 | `0x02` = Mobil App (`0x01` = GW kullanır — bkz. Bölüm 3) |

**Frame parse:**

```hex
4F | 02 | 01 | 71 | 00 0A | 00 21 | 00 | 00 00 01 95 4C D9 9E A9 | E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 E1 02 | 32 EA
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x01` | REQUEST |
| `CMD` | `0x71` | KEX_INIT |
| `SEQ` | `10` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `33` | 33 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `33 byte` | Payload tablosuna bak |
| `CRC16` | `0x32 EA` | CRC16-CCITT (SOF→payload son byte üzerinden) |

#### GW → Mobil (TX)

- **Yön:** GW → Mobil
- **CMD:** KEX_INIT `0x71`
- **MSG_TYPE:** RESPONSE (`0x02`)

| Offset | Alan | Tip | Boyut | Örnek | Açıklama |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `0` | `ephemeralPubKey` | bytes | 32 | | GW'nin bu bağlantıya özel X25519 public key'i |
| `32` | `deviceId` | ASCII | 16 | `99120583417` | GW'nin benzersiz kimliği, null ile doldurulmuş |
| `48` | `deviceCode` | ASCII | 8 | `OKGWX1` | GW model kodu |

**Frame parse:**

```hex
4F | 02 | 02 | 71 | 00 0A | 00 38 | 00 | 00 00 01 95 4C D9 9E A9 | B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 B7 39 39 31 32 30 35 38 33 34 31 37 00 00 00 00 00 4F 4B 47 57 58 31 00 00 | 11 28
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x02` | RESPONSE |
| `CMD` | `0x71` | KEX_INIT |
| `SEQ` | `10` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `56` | 56 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `56 byte` | Payload tablosuna bak |
| `CRC16` | `0x11 28` | CRC16-CCITT (SOF→payload son byte üzerinden) |

> **Not:** İki taraf da artık `sessionKey = HKDF-SHA256(X25519(myPriv, peerPub), salt=deviceId)` hesaplar. Bu anahtar sadece bu BLE bağlantısı için geçerlidir ve WiFi kimlik bilgilerini şifrelemek dışında kullanılmaz.

> **Uyarı:** MITM azaltma (opsiyonel, önerilir): GW kutusu/ekranında basılı bir PIN veya QR kod kullanılarak, kullanıcının mobil'e bu PIN'i girmesi/QR'ı taratması istenebilir. PIN, hesaplanan `sessionKey`'in bir kısmının (örn. SHA-256 ilk 6 hanesi) numeric comparison ile doğrulanmasında kullanılır. Bu, ECDH'nin aktif MITM saldırılarına karşı zayıf noktasını (pasif dinlemeye karşı zaten güvenli) kapatır.

---

<a id="gw-step-4"></a>
### Adım 4: SET_CLOUD_CONFIG — Broker ve Secret Yaz `[BLE Frame]`

Kilit protokolü v2.20 ile aynı komut (`0x06`). App, MQTT host/port/user/pass ve deviceSecret'ı GW NVS'ine yazar. Firmware'de derlenmiş URL/IP yoktur; GW HTTPS claim atmaz. Onloi Cloud'da App `POST /v1/gateways/{id}/runtime-config` ile credential alır; BYOC'ta kullanıcı broker alanlarını girer.

#### Mobil → GW (RX) — CMD: SET_CLOUD_CONFIG 0x06, REQUEST

| Offset | Alan | Tip | Boyut | Açıklama |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `flags` | uint8 | 1 | bit0=1 MQTTS/TLS |
| `1` | `port` | uint16 BE | 2 | Broker port (örn. 8883) |
| `3` | `hostLen` | uint8 | 1 | Host uzunluğu |
| `4` | `host` | ASCII | hostLen | Broker hostname veya IP |
| | `userLen` + `username` | uint8 + ASCII | 1+N | MQTT username (varsayılan `gw-{deviceId}`) |
| | `passLen` + `password` | uint8 + ASCII | 1+N | MQTT password |
| | `clientIdLen` + `clientId` | uint8 + ASCII | 1+N | 0 = varsayılan `gw-{deviceId}` |
| | `deviceSecret` | bytes | 32 | AUTH_TAG HMAC anahtarı |
| | `sessionEpoch` | uint16 BE | 2 | Oturum numarası |

> **Not:** Payload kilitle birebir aynıdır. GW kurulumunda KEX_INIT oturumu zaten vardır; bu frame CONNECT_WIFI gibi `sessionKey` ile AES-GCM taşınabilir. Kilit tarafında KEX_INIT zorunlu değildir.

#### GW → Mobil (TX) — RESPONSE, payload result=0x00

> **Not:** NVS boşsa GW MQTT'ye geçmez, BLE kurulum modunda kalır.

---

<a id="gw-step-4b"></a>
### Adım 5: GET_SSIDS / CONNECT_WIFI — Şifreli Wi-Fi Kurulumu `[BLE Frame]`

Mobil, GW'nin gördüğü Wi-Fi ağlarını ister; kullanıcı birini seçer ve şifreyi girer. Artık PAYLOAD alanı düz metin değil, `sessionKey` ile AES-GCM şifrelidir.

#### Mobil → GW (RX) — CMD: GET_SSIDS 0x03

*Payload: boş (0 byte) — bu istek şifreleme gerektirmez, sadece SEQ ile taze tutulur.*

#### GW → Mobil (TX) — CMD: GET_SSIDS 0x03, RESPONSE

| Alan | Tip | Açıklama |
| :--- | :--- | :--- |
| `nonce` | bytes[12] | AES-GCM nonce (SEQ tabanlı, bkz. Bölüm 11) |
| `ciphertext` | bytes | `AES-GCM(sessionKey, nonce, plaintext=[count, {mac,rssi,band,ssidLen,ssid}...])` |
| `authTag` | bytes[16] | GCM doğrulama etiketi |

#### Mobil → GW (RX) — CMD: CONNECT_WIFI 0x04

| Alan | Tip | Açıklama |
| :--- | :--- | :--- |
| `nonce` | bytes[12] | AES-GCM nonce |
| `ciphertext` | bytes | `AES-GCM(sessionKey, nonce, plaintext=[ssidLen, ssid, macAddress, passLen, password])` — düz metin alan yapısı orijinal Onloi CONNECT_WIFI ile birebir aynı, sadece taşıma şifreli |
| `authTag` | bytes[16] | GCM doğrulama etiketi |

> **Not:** Alan yapıları (ssidLen/ssid/macAddress/passLen/password) Bölüm 11'deki genel frame referansı ile aynıdır — tek fark, PAYLOAD'ın artık ham değil, şifreli olmasıdır. Bu tasarım kararı, Bölüm 5'te vurgulanan "aynı komut formatı, farklı taşıma güvenliği" ilkesinin GW onboarding'deki karşılığıdır.

> **Not:** Başarı sonrası (`result=0x00`) GW BLE bağlantısını kapatabilir ve Wi-Fi'ye bağlanmayı dener. `sessionKey` bu bağlantıyla birlikte atılır (kalıcı değildir). HTTPS claim yoktur — broker bilgisi Adım 4'te yazılmıştır.

---

<a id="gw-step-6"></a>
### Adım 6: MQTT Bağlantısı ve Local Key Senkronu `[MQTT]`

GW, SET_CLOUD_CONFIG NVS bilgisiyle MQTT broker'a bağlanır. Kendi local key'ini REST ile değil MQTT ile yayınlar. Firmware `api.onloi.com`'a HTTPS gitmez.

**PUBLISH** `/gateway/99120583417/status`

```json
{ "status": "online", "version": "1.0.0", "localKeyVersion": 1 }
```

**PUBLISH** `/gateway/99120583417/local_key`

```json
{
  "localKey": "<32 byte AES-256 key, base64>",
  "keyVersion": 1
}
```

> **Not:** Eski `POST /v1/gateways/claim` ve `POST /v1/gateways/{id}/local-key` cihazdan kalkmıştır. Sunucu (Onloi veya müşteri broker'ına bağlı backend) bu MQTT mesajını kalıcı saklar. App, yetkili kullanıcı için aynı key'i o buluttan çeker.

> **Not:** Rutin haberleşme Sunucu → MQTT üzerindendir. LED 🟡 Sarı → 🟢 Yeşil (bkz. Bölüm 12).

---

<a id="sec-add-via-gw"></a>
## 3. Alt Cihaz Ekleme — GW Üzerinden

GW her zaman etrafını tarar ve gördüğü BLE cihazlarını `scan_report` ile bağlı olduğu sunucuya bildirir. Kullanıcı bu listeden bir cihaz seçtiğinde GW, o cihaza bağlanıp local key exchange'i yapar. REST örnekleri Onloi Cloud içindir; BYOC'ta aynı MQTT topic'ler müşteri broker'ında çalışır.

<a id="add-gw-step-1"></a>
### Adım 1: GW Taraması — scan_report `[MQTT]`

GW, BLE advertising paketlerini dinler ve gördüğü her cihazı anlık olarak sunucuya raporlar. Alt cihazın manufacturer data'sı, GW'ninkiyle **aynı formatta** açık (şifresiz) bir `deviceCode` taşır (bkz. Bölüm 11.7) — bu sayede GW, cihaza hiç bağlanmadan (KEX_INIT yapmadan) sadece pasif dinlemeyle onun model kodunu okuyup raporlayabilir.

**PUBLISH** `/gateway/99120583417/scan_report`

```json
{
  "mac": "11:22:33:44:55:66",
  "rssi": -58,
  "data": "0201061BFF4F4B4F4B3033313000...",
  "deviceCode": "OK0310",
  "is_onloi": true,
  "claimed": false
}
```

> **Not:** Yeni alan: `deviceCode` — GW, `data` içindeki ham manufacturer data'yı kendisi parse ederek (Bölüm 11.7'deki sabit offsetlerden) çıkarır ve ayrı bir alan olarak ekler; sunucunun/mobilin ham hex'i tekrar parse etmesine gerek kalmaz. Mobil app, `deviceCode`'u kendi katalogunda (model → isim/görsel eşlemesi) arayarak taranan listede **bağlanmadan önce** cihazın adını ve görselini gösterebilir — talep edilen davranış budur. `is_onloi`: manufacturer data'daki Onloi imzasından anlaşılır. `claimed`: aynı manufacturer data içindeki 1 byte'lık "bound" flag'inden okunur (bkz. Bölüm 10, Bölüm 13). Sunucu, `claimed:true` olan ve başka bir hesaba ait cihazları mobil'e **listelemez** — bu filtre hem SDK/app seviyesinde hem sunucu seviyesinde uygulanır (defence in depth).

---

<a id="add-gw-step-2"></a>
### Adım 2: Kullanıcı Cihaz Seçer → Claim İsteği `[MQTT]`

Kullanıcı, sunucudan gelen (scan_report'tan türetilmiş) listeden bir cihaz seçer. Mobil, sunucuya "bu cihazı bu GW üzerinden claim et" isteği gönderir; sunucu bunu GW'ye MQTT ile iletir.

**HTTP:** `POST https://api.onloi.com/v1/devices/claim-via-gateway`

**Request Body:**

```json
{ "gatewayId": "99120583417", "mac": "11:22:33:44:55:66", "addrType": 0 }
```

**SUBSCRIBE (GW)** `/gateway/99120583417/device_claim`

```json
{
  "requestId": "clm_8f21a0",
  "mac": "11:22:33:44:55:66",
  "addr_type": 0,
  "service_uuid": "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
}
```

> **Not:** Yeni topic: `/gateway/{device_id}/device_claim` — GW'ye "şu MAC'i claim et" komutu verir. GW bu isteği aldığında Adım 3-5'i uygular.

---

<a id="add-gw-step-3"></a>
### Adım 3: GW → Alt Cihaz BLE Bağlantısı `[BLE]`

GW, hedef MAC'e BLE ile bağlanır ve Onloi GATT servisini keşfeder (bkz. Onloi Smart Lock Protocol Adım 1-2, birebir aynı).

GW için bu, mobil'in yaptığı taramayla aynı GATT keşif adımlarıdır — sadece taramayı/bağlantıyı ESP-IDF/NimBLE (veya benzeri) BLE central stack'i üzerinden GW firmware'i yapar.

---

<a id="add-gw-step-4"></a>
### Adım 4: KEX_INIT — GW ↔ Alt Cihaz ECDH `[BLE Frame]`

Alt cihaz henüz unclaimed olduğu için GW, Bölüm 2 Adım 3'teki ile **birebir aynı** KEX_INIT (`0x71`) frame'ini kullanır — tek fark `role` alanının `0x01` (GW) olmasıdır.

| Yön | CMD | role | Not |
| :--- | :--- | :--- | :--- |
| GW → Alt Cihaz | `KEX_INIT 0x71` REQUEST | `0x01` | GW'nin ephemeral X25519 pubkey'i |
| Alt Cihaz → GW | `KEX_INIT 0x71` RESPONSE | — | Cihazın ephemeral pubkey'i + deviceId + deviceCode |

> **Not:** Byte-seviyesi kırılım Bölüm 2 Adım 3 ve Bölüm 11'deki referans ile birebir aynı yapıdadır.

---

<a id="add-gw-step-5"></a>
### Adım 5: KEY_DELIVER — Local Key Teslimi `[BLE Frame]`

GW, güvenli rastgele sayı üreticisiyle 256-bit'lik bir `localKey` üretir, KEX_INIT'ten türetilen geçici oturum anahtarıyla şifreleyip cihaza yollar.

#### GW → Alt Cihaz (RX)

- **Yön:** GW → Alt Cihaz
- **CMD:** KEY_DELIVER `0x72`
- **MSG_TYPE:** REQUEST (`0x01`)

| Offset | Alan | Tip | Boyut | Açıklama |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `purpose` | uint8 | 1 | `0x01` = CLAIM (yeni key), `0x02` = ROTATE (bkz. Bölüm 10) |
| `1` | `nonce` | bytes | 12 | AES-GCM nonce |
| `13` | `ciphertext` | bytes | 32 | `AES-GCM(claimSessionKey, nonce, localKey)` |
| `45` | `authTag` | bytes | 16 | GCM doğrulama etiketi |

**Frame parse:**

```hex
4F | 02 | 01 | 72 | 00 0B | 00 3D | 00 | 00 00 01 95 4C D9 9E A9 | 01 9C 9C 9C 9C 9C 9C 9C 9C 9C 9C 9C 9C D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 D4 2F 2F 2F 2F 2F 2F 2F 2F 2F 2F 2F 2F 2F 2F 2F 2F | 2B 22
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x01` | REQUEST |
| `CMD` | `0x72` | KEY_DELIVER |
| `SEQ` | `11` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `61` | 61 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `61 byte` | Payload tablosuna bak |
| `CRC16` | `0x2B 22` | CRC16-CCITT (SOF→payload son byte üzerinden) |

#### Alt Cihaz → GW (TX)

- **Yön:** Alt Cihaz → GW
- **CMD:** KEY_DELIVER `0x72`
- **MSG_TYPE:** RESPONSE (`0x02`)

**Frame parse:**

```hex
4F | 02 | 02 | 72 | 00 0B | 00 01 | 00 | 00 00 01 95 4C D9 9E A9 | 00 | 46 F6
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x02` | RESPONSE |
| `CMD` | `0x72` | KEY_DELIVER |
| `SEQ` | `11` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `1` | 1 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `1 byte` | 0x00 = local key başarıyla kaydedildi, device artık claimed |
| `CRC16` | `0x46 F6` | CRC16-CCITT (SOF→payload son byte üzerinden) |

> **Not:** Cihaz bu noktadan sonra `claimed=1` flag'iyle advertise etmeye başlar (bkz. Bölüm 10, Bölüm 13).

---

<a id="add-gw-step-6"></a>
### Adım 6: GW → Sunucu: Key Senkronizasyonu ve Claim Onayı `[MQTT]`

GW, ürettiği local key'i ve cihaz kimliğini sunucuya bildirir. Sunucu bunu kalıcı olarak saklar ve hesaba bağlar.

**PUBLISH** `/gateway/99120583417/device_claim/ack`

```json
{
  "requestId": "clm_8f21a0",
  "mac": "11:22:33:44:55:66",
  "deviceId": "40119203871",
  "deviceCode": "OK0310",
  "localKey": "<32 byte AES-256 key, base64>",
  "keyVersion": 1,
  "result": "ok"
}
```

> **Not:** Yeni topic: `/gateway/{device_id}/device_claim/ack` — sunucu bu mesajı alınca `deviceId`'yi kullanıcı hesabına bağlar, `localKey`'i saklar ve mobil'e "cihaz eklendi" bildirimini gönderir. Bu andan itibaren mobil app da sunucudan bu key'i çekebilir (Bölüm 4).

---

<a id="sec-add-direct"></a>
## 4. Alt Cihaz Ekleme — Doğrudan App Üzerinden (GW'den Bağımsız)

Kullanıcı henüz bir GW'ye sahip değilse veya cihazı GW menzili dışında eklemek istiyorsa, mobil app KEX_INIT/KEY_DELIVER adımlarını **doğrudan kendisi** BLE ile yürütür — GW akışıyla birebir aynı frame'ler, sadece taraflardan biri (GW yerine) mobil'dir. REST örnekleri Onloi Cloud içindir; BYOC'ta App aynı istekleri müşterinin API'sine atar — alt cihaz firmware'inde URL yoktur.

<a id="add-direct-step-1"></a>
### Adım 1: Mobil BLE Taraması ve KEX_INIT/KEY_DELIVER `[BLE Frame]`

Onloi Smart Lock Protocol Adım 1-2'deki tarama/bağlantı akışı uygulanır; ardından Bölüm 3 Adım 4-5'teki **aynı** KEX_INIT (`role=0x02`) ve KEY_DELIVER frame'leri, GW yerine mobil tarafından yürütülür.

Fark sadece şu: `localKey`'i artık mobil app üretir (güvenli RNG ile) ve cihaza `KEY_DELIVER` ile teslim eder.

> **Not:** İki yol (GW üzerinden / doğrudan app) da **aynı CMD kataloğunu** kullanır. Bu, cihaz firmware'inin kimden bağlandığını (GW mi telefon mu) hiç bilmesine gerek olmadığını gösterir — yalnızca doğru local key ile mi konuşulduğu önemlidir (bkz. Bölüm 13).

---

<a id="add-direct-step-2"></a>
### Adım 2: Mobil → Sunucu: Key Senkronizasyonu `[HTTPS]`

Mobil, ürettiği local key'i sunucuya yükler.

**HTTP:** `POST https://api.onloi.com/v1/devices/claim-direct`

**Request Body:**

```json
{
  "deviceId": "40119203871",
  "deviceCode": "OK0310",
  "localKey": "<32 byte AES-256 key, base64>",
  "keyVersion": 1
}
```

**Response `200 OK`:**

```json
{ "result": "ok" }
```

---

<a id="add-direct-step-3"></a>
### Adım 3: GW Menüsünden Cihazın Tanınması `[MQTT]`

Kullanıcı daha sonra GW'yi de edinirse (veya cihaz zaten bir GW menzilindeyse), GW bu cihazı taramasında görür (`scan_report`, `is_onloi:true, claimed:true`). GW bu cihaza komut göndermek istediğinde, kendi local key'ine sahip olmadığı için önce sunucudan çeker.

**HTTP:** `GET https://api.onloi.com/v1/gateways/99120583417/devices/40119203871/local-key`

**Response `200 OK`:**

```json
{ "localKey": "<32 byte AES-256 key, base64>", "keyVersion": 1 }
```

> **Not:** Sunucu bu isteği, GW'nin kullanıcı hesabına ait olduğunu ve kullanıcının bu cihaza erişim yetkisi olduğunu doğruladıktan sonra yanıtlar. Böylece GW, cihaza **hiç fiziksel temas etmeden** (SESSION_INIT ile, bkz. Bölüm 5/11) bağlanabilir hale gelir.

---

<a id="sec-routing"></a>
## 5. Komut Yönlendirme Mantığı (Command Routing)

App bir komut göndermeden önce, hedef alt cihaza ulaşmak için **iki olası yol** vardır. App bunlardan hangisini kullanacağına GW'nin çevrimiçi/çevrimdışı durumuna bakarak karar verir — kullanıcı bu kararın farkına varmaz.

```text
Komut gönderilecek
        │
        ▼
  GW son bilinen durumu ONLINE mi?  ──── (MQTT LWT + heartbeat, aşağıya bak)
        │                       │
       EVET                    HAYIR
        │                       │
        ▼                       ▼
 Sunucu → MQTT → GW → BLE   Mobil doğrudan BLE ile
 (Bölüm 8, Yol A)           alt cihaza bağlanır (Bölüm 8, Yol B)
        │                       │
        └────────┬──────────────┘
                  ▼
     Alt cihaza SESSION_INIT (0x70) ile authenticate ol
                  │
                  ▼
     AYNI CMD kataloğu ile komut gönder
     (örn. REMOTE_OPEN 0x40) — sadece taşıma değişti
```

**Önemli ilke:** Bu iki yol, alt cihaza ulaşırken kullandığı taşıma katmanı (MQTT+BLE-relay vs. doğrudan BLE) dışında **birebir aynı frame formatını** kullanır. GW için de mobil için de hedef cihazla konuşma protokolü SESSION_INIT → (yetkilendirilmiş) CMD akışıdır; cihaz firmware'i zaten kimin bağlandığını ayırt etmez (bkz. Bölüm 13).

<a id="routing-step-1"></a>
### Adım 1: GW Online/Offline Tespiti `[MQTT]`

App, GW'nin durumunu iki mekanizmanın birleşimiyle takip eder: MQTT LWT (broker taraflı, anlık) ve uygulama seviyesi heartbeat (sunucu taraflı, ek doğrulama).

**SUBSCRIBE** `/gateway/99120583417/status`

```json
{ "status": "online", "version": "1.0.0", "localKeyVersion": 1 }
```

> **Not:** GW bağlantısı beklenmedik şekilde koparsa (soket TCP RST/timeout), broker LWT mekanizmasıyla otomatik olarak `{"status":"offline"}` basar. Bu, GW'nin kendi isteğiyle kapanması ile ağ kopması arasındaki farkı sunucuya bildirmenin standart yoludur.

| Sinyal | Periyot | Amaç |
| :--- | :--- | :--- |
| MQTT Keep-Alive (PINGREQ/PINGRESP) | 30 sn (broker seviyesi) | TCP bağlantısının canlılığı — LWT bunun üzerine kuruludur |
| Uygulama heartbeat (`status` topic'inde periyodik `online` publish) | 60 sn | GW'nin sadece bağlı değil, aynı zamanda çalışır durumda olduğunu teyit eder |
| Sunucu "son görülme" penceresi | 90 sn (heartbeat×1.5) | Bu süre içinde ne LWT offline ne yeni heartbeat gelmezse sunucu GW'yi "muhtemelen offline" işaretler |

> **Not:** Sunucu, GW için tuttuğu durumu (`online`/`offline`/`unknown`) mobil'in komut gönderme isteğine verdiği yanıtta (veya bir push bildirimiyle) mobil'e bildirir; yönlendirme kararını nihayetinde mobil app verir.

---

<a id="routing-step-2"></a>
### Adım 2: SESSION_INIT — Her Yeni Bağlantıda Yeniden Doğrulama `[BLE Frame]`

Native bonding olmadığı için her yeni GATT bağlantısı "soğuk"tur — cihaz karşı tarafı tanımaz. Bağlanan taraf (GW veya mobil), zaten sahip olduğu `localKey`'i kullanarak bu bağlantıyı SESSION_INIT ile "ısıtır". Bu adım hem GW-relay hem direct-BLE yolunda birebir aynıdır.

#### Bağlanan taraf (GW veya Mobil) → Alt Cihaz (RX)

- **Yön:** GW/Mobil → Alt Cihaz
- **CMD:** SESSION_INIT `0x70`
- **MSG_TYPE:** REQUEST (`0x01`)

| Offset | Alan | Tip | Boyut | Açıklama |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `ephemeralPubKey` | bytes | 32 | Bu bağlantıya özel X25519 public key (forward secrecy için) |
| `32` | `connNonce` | bytes | 8 | Taze, rastgele nonce |
| `40` | `proof` | bytes | 16 | `HMAC-SHA256(localKey, ephemeralPubKey‖connNonce‖deviceId)[0:16]` — localKey'in ifşa edilmeden ispatı |

**Frame parse:**

```hex
4F | 02 | 01 | 70 | 00 2A | 00 38 | 00 | 00 00 01 95 4C D9 9E A9 | 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 6A 11 22 33 44 55 66 77 88 9F 9F 9F 9F 9F 9F 9F 9F 9F 9F 9F 9F 9F 9F 9F 9F | 43 40
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x01` | REQUEST |
| `CMD` | `0x70` | SESSION_INIT |
| `SEQ` | `42` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `56` | 56 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `56 byte` | Payload tablosuna bak |
| `CRC16` | `0x43 40` | CRC16-CCITT (SOF→payload son byte üzerinden) |

#### Alt Cihaz → GW/Mobil (TX) — Başarılı

- **Yön:** Alt Cihaz → GW/Mobil
- **CMD:** SESSION_INIT `0x70`
- **MSG_TYPE:** RESPONSE (`0x02`)
- **STATUS:** OK (`0x00`)

| Offset | Alan | Tip | Boyut | Açıklama |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `ephemeralPubKey` | bytes | 32 | Cihazın bu bağlantıya özel X25519 public key'i |
| `32` | `ackProof` | bytes | 16 | `HMAC-SHA256(localKey, deviceEphemeralPubKey‖connNonce)[0:16]` |

**Frame parse:**

```hex
4F | 02 | 02 | 70 | 00 2A | 00 30 | 00 | 00 00 01 95 4C D9 9E A9 | C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 C3 5D 5D 5D 5D 5D 5D 5D 5D 5D 5D 5D 5D 5D 5D 5D 5D | BB 02
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x02` | RESPONSE |
| `CMD` | `0x70` | SESSION_INIT |
| `SEQ` | `42` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `48` | 48 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `48 byte` | Payload tablosuna bak — AUTHENTICATED |
| `CRC16` | `0xBB 02` | CRC16-CCITT (SOF→payload son byte üzerinden) |

> **Not:** İki taraf artık `sessionKey = HKDF-SHA256(X25519(myEph, peerEph), salt=connNonce)` hesaplar. Bu bağlantı artık **AUTHENTICATED** durumdadır; bundan sonraki her frame'in PAYLOAD'ı bu `sessionKey` ile AES-GCM şifrelenir, nonce SEQ'ten türetilir (bkz. Bölüm 11).

#### Alt Cihaz → GW/Mobil (TX) — Başarısız

- **Yön:** Alt Cihaz → GW/Mobil
- **CMD:** SESSION_INIT `0x70`
- **MSG_TYPE:** RESPONSE (`0x02`)
- **STATUS:** AUTH_FAILED (`0x01`)

*Payload: boş (0 byte)*

**Frame parse:**

```hex
4F | 02 | 02 | 70 | 00 2A | 00 00 | 01 | 00 00 01 95 4C D9 9E A9 | 2A 51
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x02` | RESPONSE |
| `CMD` | `0x70` | SESSION_INIT |
| `SEQ` | `42` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `0` | 0 byte payload |
| `STATUS` | `0x01` | Hata kodu 0x01 |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `CRC16` | `0x2A 51` | CRC16-CCITT (SOF→payload son byte üzerinden) |

> **Uyarı:** `proof` yanlışsa (yanlış/eski local key, veya cihaz henüz claimed değilse) cihaz STATUS `0x01` döner ve bağlantıyı Bölüm 13'teki timeout mekanizmasıyla kapatır.

---

<a id="routing-step-3"></a>
### Adım 3: Yol A / Yol B — Aynı Komutun İki Taşıması `[MQTT Frame]`

SESSION_INIT sonrası, örneğin bir uzaktan kilit açma komutu (`REMOTE_OPEN 0x40`) iki yoldan biriyle iletilir; frame'in kendisi (CMD, PAYLOAD şifreleme yöntemi) değişmez.

| Özellik | Yol A — GW Online | Yol B — GW Offline (fallback) |
| :--- | :--- | :--- |
| Taşıma | App → Sunucu (HTTPS) → MQTT `/command` → GW → BLE | App → doğrudan BLE |
| SESSION_INIT kim yapar | GW | Mobil App |
| localKey nereden gelir | GW'de zaten var (Bölüm 3) veya sunucudan çekilir (Bölüm 4 Adım 3) | Sunucudan mobil'e çekilir (kullanıcı yetkisi doğrulanarak) |
| Frame formatı | **Birebir aynı** — SOF..CRC16, aynı CMD kataloğu | **Birebir aynı** — SOF..CRC16, aynı CMD kataloğu |

> **Not:** Bu tasarımın pratik sonucu: alt cihaz firmware'i, komutun GW'den mi telefondan mı geldiğini bilmesine **gerek kalmadan** tek bir kod yoluyla her ikisini de işler.

---

<a id="sec-mqtt-topics"></a>
## 6. MQTT Topic'lerinin Genişletilmesi

Aşağıdaki temel topic’ler korunur/genişletilir; local-key ve v1.4 senkronu için ek topic’ler vardır. Tüm topic'ler `/gateway/{device_id}/...` önekini kullanır ve QoS 1 ile publish/subscribe edilir.

### 6.1 Temel Topic'ler (Genişletilmiş)

| Topic | Yön | Değişiklik |
| :--- | :--- | :--- |
| `/gateway/{device_id}/status` | GW → Sunucu | `localKeyVersion` alanı eklendi (Bölüm 2 Adım 6) |
| `/gateway/{device_id}/scan_report` | GW → Sunucu | `is_onloi` artık local-key farkındalığıyla ilişkili; yeni `deviceCode` ve `claimed` alanları eklendi (Bölüm 3 Adım 1, Bölüm 11.7) |
| `/gateway/{device_id}/notify` | GW → Sunucu | GW, BLE’den gelen şifreli frame’i **decrypt eder**. JSON’da `data` (ham hex, opsiyonel audit) + `decrypted_data` (plaintext Onloi frame hex) + `targetDeviceId` bulunur (bkz. Bölüm 7). |
| `/gateway/{device_id}/command` | Sunucu → GW | `mac, addr_type, service_uuid, char_uuid` korunur; `command` artık **plaintext** Onloi frame hex’idir. BLE AES-GCM/SEQ’i GW uygular (bkz. Bölüm 8). |
| `/gateway/{device_id}/ota` | Sunucu → GW | Ortak OTA (v2.20). Semantik: [v2.20 OTA](../onloi_protokol/Onloi%20Protocol%20Documentation%20v2.20.html#phase-ota) / Bölüm 9. Alt cihaz için BLE aktarım `0x78–0x7B`. |
| `/gateway/{device_id}/local_key` | GW → Sunucu | GW kendi local key'ini MQTT ile senkronlar (eski HTTPS `/local-key` kalktı) |

### 6.2 Yeni Topic'ler

<a id="topic-step-1"></a>
#### 1. device_claim / device_claim/ack `[MQTT]`

Bir alt cihazı GW üzerinden claim etme isteği ve sonucu (detaylı akış: Bölüm 3).

**SUBSCRIBE (GW)** `/gateway/{device_id}/device_claim`

```json
{ "requestId": "clm_8f21a0", "mac": "11:22:33:44:55:66", "addr_type": 0, "service_uuid": "6E400001-..." }
```

**PUBLISH (GW)** `/gateway/{device_id}/device_claim/ack`

```json
{ "requestId": "clm_8f21a0", "mac": "11:22:33:44:55:66", "deviceId": "40119203871", "deviceCode": "OK0310", "localKey": "<base64>", "keyVersion": 1, "result": "ok" }
```

---

<a id="topic-step-2"></a>
#### 2. device_unclaim / device_unclaim/ack `[MQTT]`

Bir alt cihazın hesaptan kaldırılması (bkz. Bölüm 10). GW cihaza bağlanıp `UNCLAIM (0x73)` frame'ini gönderir, cihazın local key'ini siler.

**SUBSCRIBE (GW)** `/gateway/{device_id}/device_unclaim`

```json
{ "requestId": "unc_2b91f4", "targetDeviceId": "40119203871" }
```

**PUBLISH (GW)** `/gateway/{device_id}/device_unclaim/ack`

```json
{ "requestId": "unc_2b91f4", "targetDeviceId": "40119203871", "result": "ok" }
```

> **Not:** Sunucu, ack alınca `targetDeviceId` için sakladığı local key'i siler ve hesap eşleşmesini kaldırır.

---

<a id="topic-step-3"></a>
#### 3. key_rotate / key_rotate/ack `[MQTT]`

Bir alt cihazın local key'inin periyodik veya olay tabanlı (bkz. Bölüm 10) rotasyonu.

**SUBSCRIBE (GW)** `/gateway/{device_id}/key_rotate`

```json
{ "requestId": "rot_71ac02", "targetDeviceId": "40119203871", "currentKeyVersion": 1 }
```

**PUBLISH (GW)** `/gateway/{device_id}/key_rotate/ack`

```json
{ "requestId": "rot_71ac02", "targetDeviceId": "40119203871", "newLocalKey": "<base64>", "keyVersion": 2, "result": "ok" }
```

---

<a id="topic-step-4"></a>
#### 4. sub_ota / sub_ota/ack `[MQTT]`

Alt cihaz OTA’sı: (A) BLE-only → GW target `0x03` (alt ESP) veya `0x04` (alt STM); GW HTTPS indirir, BLE’de `0x78–0x7B` ile yazar. (B) Wi-Fi’li alt cihaz → kendi deviceId + 0x01; GW plaintext frame’i şifreleyip iletir. Ortak kaynak: [v2.20 OTA](../onloi_protokol/Onloi%20Protocol%20Documentation%20v2.20.html#phase-ota).

**SUBSCRIBE (GW)** `/gateway/{device_id}/sub_ota`

```json
{
  "targetDeviceId": "40119203871",
  "mac": "11:22:33:44:55:66",
  "addr_type": 0,
  "firmwareTarget": 3,
  "command": "4F020453..."
}
```

> **Not:** `command` plaintext `FIRMWARE_UPDATE (0x53)` frame hex’idir. BLE-only’de GW HTTPS indirir → doğrular → alt cihaza `BLE_OTA_START/CHUNK/FINISH` uygular. Wi-Fi’li alt cihazda yalnızca komut iletilir (cihaz kendi HTTPS’ini yapar).

**PUBLISH (GW)** `/gateway/{device_id}/sub_ota/ack`

```json
{ "targetDeviceId": "40119203871", "requestId": 12304, "result": "accepted" }
```

> **Not:** İlerleme `FIRMWARE_STATUS` olarak alt cihazdan/GW’den gelir ve Bölüm 7 `notify` ile sunucuya iletilir.

---

<a id="topic-step-5"></a>
#### 5. subkey_sync — Telefonda claim edilen key’i GW’ye ver `[MQTT]`

Kullanıcı alt cihazı doğrudan telefonla (BLE) ekleyip sonra ortama Gateway kurduğunda, GW’nin o alt cihaza SESSION_INIT yapabilmesi için sunucu `localKey` bilgisini GW’ye iletir.

**SUBSCRIBE (GW)** `/gateway/{device_id}/subkey_sync`

```json
{
  "requestId": "sks_4c91e2",
  "targetDeviceId": "40119203871",
  "mac": "11:22:33:44:55:66",
  "addr_type": 0,
  "localKey": "<base64, 32 byte>",
  "keyVersion": 1
}
```

**PUBLISH (GW)** `/gateway/{device_id}/subkey_sync/ack`

```json
{ "requestId": "sks_4c91e2", "targetDeviceId": "40119203871", "result": "ok" }
```

> **Not:** Alternatif: aynı alanlar `/command` meta içinde de gönderilebilir; tercih edilen kanal `subkey_sync`’tir. Key NVS’e yazılır; sonraki komutlarda SESSION_INIT için kullanılır.

---

<a id="sec-telemetry"></a>
## 7. Telemetri Akışı (Alt Cihaz → GW → Sunucu)

Alt cihaz, kendi başına bir olay yaşadığında (kilit açıldı, PIN girildi, buton basıldı vb.) AUTHENTICATED bağlantısı üzerinden bir **EVENT** frame'i notify eder. v1.4’te deşifre **GW**’dedir; sunucu plaintext frame alır.

<a id="telemetry-step-1"></a>
### Adım 1: Alt Cihaz — Şifreli EVENT Notify `[BLE Frame]`

Örnek: Kullanıcı kilidi anahtarla (yerel) açtı. Cihaz, mevcut AUTHENTICATED bağlantısı üzerinden bir `LOCK_OPENED (0x10)` EVENT frame'i gönderir.

- **Yön:** Alt Cihaz → GW (TX notify)
- **CMD:** LOCK_OPENED `0x10`
- **MSG_TYPE:** EVENT (`0x03`)

| Alan | Tip | Açıklama |
| :--- | :--- | :--- |
| `nonce` | bytes[12] | AES-GCM nonce (SEQ tabanlı) |
| `ciphertext` | bytes[3] | `AES-GCM(sessionKey, nonce, plaintext=[accessMethod, localId(2)])` — alan yapısı orijinal Onloi LOCK_OPENED ile aynı |
| `authTag` | bytes[16] | GCM doğrulama etiketi |

**Frame parse:**

```hex
4F | 02 | 03 | 10 | 00 5B | 00 1F | 00 | 00 00 01 95 4C D9 9E A9 | 33 33 33 33 33 33 33 33 33 33 33 33 0E 9A FF 88 88 88 88 88 88 88 88 88 88 88 88 88 88 88 88 | 0F BB
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x03` | EVENT |
| `CMD` | `0x10` | LOCK_OPENED |
| `SEQ` | `91` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `31` | 31 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `31 byte` | Payload tablosuna bak — AES-GCM şifreli |
| `CRC16` | `0x0F BB` | CRC16-CCITT (SOF→payload son byte üzerinden) |

---

<a id="telemetry-step-2"></a>
### Adım 2: GW — Decrypt + Notify (v1.4) `[MQTT]`

GW CRC’yi doğrular, aktif `sessionKey` ile PAYLOAD’ı AES-256-GCM decrypt eder, SEQ/replay kontrolünü uygular ve sonucu `notify` topic’ine basar.

**PUBLISH** `/gateway/99120583417/notify`

```json
{
  "mac": "11:22:33:44:55:66",
  "targetDeviceId": "40119203871",
  "seq": 91,
  "data": "4F0203100...0FBB",
  "decrypted_data": "4F0203100...<plaintext payload>...CRC"
}
```

> **Bilgi — v1.4 tasarım kararı:** BLE oturumunun sahibi GW’dir; `connNonce` ve `SEQ` yalnızca onda vardır. Bu yüzden sunucu bağımsız `sessionKey` türetip downlink üretemezdi (v1.3 kör relay pratikte kırılıyordu). MQTT zaten TLS ile korunduğu için GW decrypt eder; sunucu iş mantığını plaintext frame üzerinde yürütür. Hassas log politikası ürün/operasyon kararıdır — protokol GW’nin plaintext görmesini kabul eder.

> **Not:** AUTHENTICATED bağlantı spontane event’ler için açık tutulur (PIN_ENTERED, NFC_SCANNED, DOOR_POSITION, BOLT_STATE, HANDLE_EVENT, TIME_SYNC, OFFLINE_LOG_BATCH, FP/NFC enroll ara adımları).

---

<a id="telemetry-step-3"></a>
### Adım 3: Sunucu — İşleme `[HTTPS]`

Sunucu `decrypted_data` (veya eşdeğer parse edilmiş alanlar) üzerinden olayı işler: DB güncelleme, push, yetki yanıtı (`/command` ile geri). BLE şifre çözme sunucuda tekrarlanmaz.

> **Uyarı:** GW’de `localKey` yoksa SESSION_INIT kurulamaz; telemetri alınamaz. Telefonda claim edilmiş cihazlar için önce `subkey_sync` gerekir. Key yokken telemetri yalnızca mobil doğrudan bağlıyken toplanır.

---

<a id="sec-cmd-flow"></a>
## 8. Sunucu/App → Alt Cihaz Komut Akışı

İki yol: Yol A (GW online) ve Yol B (doğrudan BLE). v1.4’te Yol A’da şifrelemeyi **GW** yapar; Yol B’de **Mobil** yapar. Sunucu BLE sessionKey/SEQ bilmez.

<a id="cmdflow-step-1"></a>
### Adım 1: Yol A — GW Online (Sunucu → MQTT → GW → BLE) `[MQTT Frame]`

Örnek: Kullanıcı mobil'den "uzaktan aç" butonuna basar. GW online olduğu için komut Sunucu üzerinden gider.

**HTTP:** `POST https://api.onloi.com/v1/devices/40119203871/remote-open`

**Request Body** *(Authorization: Bearer <kullanıcı JWT>)*:

```json
{ "requestId": "ro_9a41c2" }
```

Sunucu yetkiyi doğrular ve **plaintext** Onloi frame üretir (CMD `REMOTE_OPEN 0x40`, MSG_TYPE `COMMAND 0x04`, PAYLOAD şifresiz). BLE `sessionKey` / SEQ sunucuda yoktur — MQTT TLS yeterlidir:

**SUBSCRIBE (GW)** `/gateway/99120583417/command`

```json
{
  "mac": "11:22:33:44:55:66",
  "addr_type": 0,
  "targetDeviceId": "40119203871",
  "command": "4F02044000...<plaintext payload>...CRC"
}
```

> **Not — GW adımları:** (1) Hedef için AUTHENTICATED oturum yoksa `SESSION_INIT (0x70)` kurar. (2) Frame’e sıradaki `SEQ` yazar. (3) PAYLOAD’ı `sessionKey` + `nonce = connNonce XOR BE64(SEQ)` ile AES-256-GCM şifreler. (4) BLE RX’e yazar. (5) RESPONSE’u decrypt edip `/notify` ile sunucuya döner.

> **Bilgi:** Aynı model tüm v2.20 komutları için geçerlidir: `REMOTE_CLOSE`, `FP_ENROLL_START`, `NFC_ENROLL_START`, `TIME_SYNC` yanıtı, PIN/NFC yetki yanıtı, `FACTORY_RESET` vb. Çok adımlı akışlarda GW bağlantıyı kapatmaz.

**Frame parse (GW’nin BLE’ye yazdığı şifreli frame — örnek):**

```hex
4F | 02 | 04 | 40 | 00 3A | 00 1D | 00 | 00 00 01 95 4C D9 9E A9 | 77 77 77 77 77 77 77 77 77 77 77 77 A1 9E 9E 9E 9E 9E 9E 9E 9E 9E 9E 9E 9E 9E 9E 9E 9E | 7A 06
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x04` | COMMAND |
| `CMD` | `0x40` | REMOTE_OPEN |
| `SEQ` | `58` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `29` | 29 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `29 byte` | Payload tablosuna bak — AES-GCM şifreli |
| `CRC16` | `0x7A 06` | CRC16-CCITT (SOF→payload son byte üzerinden) |

#### Alt Cihaz → GW (TX) → GW → Sunucu (notify relay, Bölüm 7'deki gibi)

```hex
4F | 02 | 02 | 40 | 00 3A | 00 1D | 00 | 00 00 01 95 4C D9 9E A9 | 77 77 77 77 77 77 77 77 77 77 77 77 00 4C 4C 4C 4C 4C 4C 4C 4C 4C 4C 4C 4C 4C 4C 4C 4C | 46 F7
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x02` | RESPONSE |
| `CMD` | `0x40` | REMOTE_OPEN |
| `SEQ` | `58` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `29` | 29 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `29 byte` | Payload tablosuna bak — AES-GCM şifreli, result=0x00 (açıldı) |
| `CRC16` | `0x46 F7` | CRC16-CCITT (SOF→payload son byte üzerinden) |

> **Not:** GW RESPONSE’u decrypt eder ve Bölüm 7’deki gibi `notify` (decrypted_data) ile sunucuya basar; sunucu mobil’e sonucu döner.

---

<a id="cmdflow-step-2"></a>
### Adım 2: Yol B — GW Offline (Mobil → Doğrudan BLE) `[BLE Frame]`

Aynı senaryo, ama GW çevrimdışı ve alt cihaz mobil'in BLE menzilinde.

| Adım | Açıklama |
| :--- | :--- |
| 1 | Mobil, sunucudan cihazın `localKey`'ini çeker (Bölüm 4 Adım 3'teki ile aynı endpoint) |
| 2 | Mobil, cihaza BLE ile bağlanır, GATT keşfi yapar |
| 3 | Mobil, SESSION_INIT (`0x70`) ile AUTHENTICATED olur (Bölüm 5 Adım 2 — birebir aynı frame) |
| 4 | Mobil, `REMOTE_OPEN (0x40)` frame'ini **kendisi üretir ve kendi türettiği `sessionKey` ile şifreler** — sunucu bu akışa dahil değildir, sadece sonucu (Bölüm 8 Adım 3) bilgilendirme amaçlı öğrenir |
| 5 | Cihaz doğrudan mobil'e RESPONSE döner; mobil kendi `sessionKey`'i ile decrypt eder ve sonucu ekranda gösterir |

> **Not:** Frame'in kendisi (CMD 0x40, MSG_TYPE COMMAND, şifreli PAYLOAD yapısı) Yol A ile **birebir aynıdır** — sadece kim ürettiği/şifrelediği ve taşıdığı değişir.

---

<a id="cmdflow-step-3"></a>
### Adım 3: Yol B Sonrası — Sunucuyu Bilgilendirme `[HTTPS]`

Mobil, offline modda gerçekleştirdiği işlemi (audit log/geçmiş için) internet'e döndüğünde sunucuya bildirir.

**HTTP:** `POST https://api.onloi.com/v1/devices/40119203871/events`

**Request Body:**

```json
{ "requestId": "ro_9a41c2", "event": "REMOTE_OPEN", "result": "ok", "via": "direct_ble", "timestamp": 1774032000000 }
```

> **Not:** Bu, ilkedeki (Bölüm 5) "kullanıcı fark etmeden fallback" davranışını tamamlar: aynı buton, aynı sonuç, farklı taşıma — sunucu geçmişi de nihayetinde tutarlı kalır.

---

<a id="cmdflow-step-4"></a>
### Adım 4: Bağlantı Sürekliliği (Multi-Step & Events) `[BLE]`

Tek seferlik `REMOTE_OPEN` dışında GW’nin AUTHENTICATED bağlantıyı açık tutması gerekir.

| Senaryo | Davranış |
| :--- | :--- |
| FP / NFC enroll | `FP_ENROLL_START (0x46)` / `NFC_ENROLL_START (0x44)` sonrası ara event’ler (`0x24/0x25/0x26`, `0x22/0x23`) bitene kadar bağlantı açık; her adım `/notify` ile sunucuya akar. |
| Spontane event | `PIN_ENTERED`, `NFC_SCANNED`, `BUTTON_UNLOCK_REQ`, `DOOR_POSITION`, `BOLT_STATE`, `HANDLE_EVENT`, `TIME_SYNC`, `OFFLINE_LOG_BATCH` — bağlı peer üzerinden anında notify. |
| Idle timeout | Ürün politikası: örn. N dakika event/komut yoksa bağlantı kapatılabilir; sonraki komutta yeniden SESSION_INIT. |

---

<a id="sec-ota"></a>
## 9. Firmware Güncelleme (OTA)

**Tek kaynak kural:** Ortak OTA semantiği ve BLE chunk komutları:

[**Onloi Protocol Documentation v2.20 — Firmware Güncelleme (OTA)**](../onloi_protokol/Onloi%20Protocol%20Documentation%20v2.20.html#phase-ota)

`FIRMWARE_UPDATE (0x53)`, HTTPS imzalı URL, SHA-256/CRC32 bağlayıcıdır. Alt cihaz BLE aktarımı `BLE_OTA_START/CHUNK/FINISH/ABORT (0x78–0x7B)` ile yapılır. Aşağıda GW uygulaması özetlenir.

<a id="ota-step-1"></a>
### Adım 1: Ortak model (özet — detay v2.20) `[MQTT + HTTPS]`

| Target | Hex | GW bağlamı |
| :--- | :--- | :--- |
| UNIT1_ESP | `0x01` | GW’nin kendi ESP FW’si |
| UNIT2_STM | `0x02` | Tipik GW’de yok (TARGET_INVALID) |
| UNIT3_BLE_SUB_ESP | `0x03` | Alt cihaz ESP32: GW HTTPS → BLE `unitTarget=0x01` |
| UNIT4_BLE_SUB_STM | `0x04` | Alt cihaz STM32: GW HTTPS → BLE `unitTarget=0x02` (alt ESP staging → UART) |

> **Bilgi:** Eski JSON `/ota` {url, sha256, signature} modeli kullanılmaz. v1.3’teki tek `0x03 = UNIT3_BLE_SUB` ayrımı v1.4/v2.20’de 0x03/0x04 olarak netleşti.

---

<a id="ota-step-2"></a>
### Adım 2: GW kendi FW’si (0x01) `[Gateway]`

GW bir Onloi cihazıdır. `POST /v1/devices/{gwId}/firmware/update` → `FIRMWARE_UPDATE` target=0x01 → HTTPS → self-apply. Detay: v2.20.

---

<a id="ota-step-3"></a>
### Adım 3: BLE-only alt cihaz (0x03 / 0x04) `[MQTT + BLE OTA]`

Alt cihaz HTTPS yapamaz. İmajı GW indirir; BLE üzerinden v2.20 `0x78–0x7B` ile aktarır.

1. Mobil/admin: `POST /v1/devices/{gwId}/firmware/update` body: `firmwareTarget: 3|4` + `subDeviceId` ve/veya `subMac`
2. Sunucu GW’ye plaintext `FIRMWARE_UPDATE (0x53)` gönderir (target=0x03 veya 0x04)
3. GW HTTPS indirir → SHA-256 + CRC32 doğrular → `BLE_SUB_IMAGE_READY` durumu
4. GW alt cihaza SESSION_INIT kurar (yoksa)
5. `BLE_OTA_START (0x78)` — `unitTarget=0x01` (ESP) veya `0x02` (STM)
6. `BLE_OTA_CHUNK (0x79)` — windowed ACK (her 16 pakette / sonda RESPONSE)
7. `BLE_OTA_FINISH (0x7A)` — doğrulama + apply; STM ise alt ESP UART yazar
8. İlerleme `FIRMWARE_STATUS` → `/notify`

> **Uyarı:** Wi-Fi’li alt kilit kendi `deviceId` + target `0x01` ile OTA yapar. `0x03/0x04` yalnızca BLE-only periferaller içindir.

> **Not:** Byte layout, hata kodları ve windowed ACK: [v2.20 BLE OTA](../onloi_protokol/Onloi%20Protocol%20Documentation%20v2.20.html#phase-ble-ota).

---

<a id="ota-step-4"></a>
### Adım 4: Wi-Fi’li alt cihaz — komut iletimi (0x01) `[MQTT]`

Alt cihaz kendi HTTPS OTA’sını yapabiliyorsa GW plaintext `FIRMWARE_*` frame’lerini şifreleyip BLE/MQTT yoluna iletir. Bu `0x03/0x04` değildir.

---

<a id="ota-step-5"></a>
### Adım 5: Mobil doğrudan OTA (GW yok / offline) `[BLE]`

Yol B: Mobil imajı HTTPS indirir, alt cihaza SESSION_INIT + `0x78→0x79→0x7A` uygular (v2.20). Alt cihaz firmware’i GW mi mobil mi bilmez.

---

<a id="sec-edge"></a>
## 10. Güvenlik ve Kenar Durumlar

<a id="edge-step-1"></a>
### Adım 1: Key Rotasyonu `[MQTT]`

Bir cihaz her yeniden claim edildiğinde (veya periyodik/olay tabanlı olarak) local key yenilenmelidir.

| Tetikleyici | Akış |
| :--- | :--- |
| Cihaz yeniden claim edildi (önce unclaim edilmiş, sonra tekrar eklendi) | Bölüm 3/4'teki KEX_INIT + KEY_DELIVER (`purpose=0x01 CLAIM`) akışı sıfırdan çalışır |
| Kullanıcı "cihaz paylaşımını iptal et" veya "tüm oturumları kapat" dedi | Sunucu `/key_rotate` topic'i ile GW'yi (veya mobil'i) tetikler; GW cihaza **zaten AUTHENTICATED** bir bağlantı üzerinden `KEY_DELIVER (purpose=0x02 ROTATE)` gönderir |
| Periyodik güvenlik politikası (örn. 90 günde bir) | Sunucu, süresi gelen cihazlar için otomatik `/key_rotate` tetikler |

> **Not:** ROTATE, CLAIM'den farklı olarak yeni bir ECDH bootstrap'ı gerektirmez — çünkü taraf zaten geçerli bir `sessionKey`'e (mevcut local key ile authenticate olmuş) sahiptir. Yeni key, bu mevcut `sessionKey` ile şifrelenip iletilir. Rotasyon sonrası eski key sunucuda `keyVersion-1` olarak kısa süre (grace period) tutulabilir, böylece rotasyon anında bağlı olmayan taraflar (örn. offline bir telefon) key'i senkronize edene kadar eski frame'lerini reddedilmeden tamamlayabilir.

---

<a id="edge-step-2"></a>
### Adım 2: Cihaz Reset / Unclaim Senaryosu `[Firmware]`

İki farklı reset türü vardır ve karıştırılmamalıdır.

| Tür | Nasıl tetiklenir | Etki |
| :--- | :--- | :--- |
| **Soft Unclaim** (app-layer, bu döküman kapsamında) | `UNCLAIM (0x73)` frame'i, AUTHENTICATED bağlantı üzerinden | Sadece `localKey` ve `claimed` flag'i temizlenir. Cihaz yapılandırması (WiFi vb. GW için) korunur. |
| **Hard Factory Reset** (mevcut Onloi protokolü, `FACTORY_RESET 0x50` / `LOCAL_FACTORY_RESET 0x61`) | Sunucu komutu veya cihaz üzerindeki fiziksel buton kombinasyonu | Her şey silinir: `localKey`, WiFi ayarları, eşleşme geçmişi — cihaz sıfırdan Bölüm 2/3'teki gibi tekrar kurulmalıdır |

> **Not:** Kullanıcı "cihazı hesabımdan kaldır" dediğinde varsayılan davranış Soft Unclaim'dir — cihaz fiziksel olarak elden çıkmadığı için WiFi gibi ayarları tekrar girmeye zorlamak gereksizdir.

---

<a id="edge-step-3"></a>
### Adım 3: Replay / Nonce Koruması `[Firmware]`

Her bağlantı (peer context) için son görülen SEQ değeri saklanır; gelen her frame bu değerden büyük olmalıdır.

| Katman | Koruma |
| :--- | :--- |
| Bağlantı seviyesi (SESSION_INIT sonrası) | Her AUTHENTICATED bağlantı için `lastSeq` tutulur, gelen frame'in SEQ'i ≤ lastSeq ise `STATUS: REPLAY_DETECTED (0x02)` ile reddedilir (bkz. Bölüm 11, Bölüm 13) |
| Şifreleme seviyesi | AES-GCM nonce'ı SEQ'ten deterministik türetilir (`nonce = connNonce XOR SEQ`); bu, aynı nonce'ın iki farklı PAYLOAD için asla tekrar kullanılmamasını garanti eder — GCM güvenliği için kritiktir |
| Bağlantılar arası | SEQ sayaçları bağlantıya özeldir (connection-scoped), her yeni SESSION_INIT sıfırdan başlar — bu yüzden connNonce her seferinde tazedir ve önceki bağlantıdan capture edilmiş bir frame yeni bağlantıda replay edilemez |

---

<a id="edge-step-4"></a>
### Adım 4: Çakışma Yönetimi — GW ve App Aynı Anda Bağlanmaya Çalışırsa `[Firmware]`

Alt cihaz donanımı (tipik BLE SoC'lerde) genelde 1-4 arası eşzamanlı GATT bağlantısını destekler. Sistem tasarımı olarak iki politika tanımlanır; ürün gereksinimlerine göre biri seçilir.

| Politika | Davranış | Artı/Eksi |
| :--- | :--- | :--- |
| **A — Çoklu bağlantıya izin ver** (varsayılan öneri) | GW ve N telefon aynı anda AUTHENTICATED olabilir; her biri kendi `peer context`'inde (bkz. Bölüm 13) izlenir | + Kullanıcı deneyimi kesintisiz + BLE stack limiti dahilinde <br>− Donanım bağlantı limitini paylaşmaları gerekir |
| B — Tek aktif bağlantı, kuyruk/retry | Yeni bağlantı isteği gelirse cihaz meşgulse `STATUS: BUSY (0x06)` döner; istemci exponential backoff ile tekrar dener | + Basit kaynak yönetimi <br>− GW ile app arasında öncelik çakışması kullanıcı deneyimini bozabilir |

> **Not:** Öncelik kuralı (Politika B seçilirse): **GW'nin bağlantısı önceliklidir** — çünkü GW, sunucu tarafından yönetilen ve zaman kritik komutları (uzaktan açma gibi) taşıyan tarafdır. Mobil'in doğrudan BLE denemesi, GW zaten bağlıysa retry/backoff ile bekler; GW zaten offline'sa (Bölüm 5) bu çakışma hiç oluşmaz.

---

<a id="edge-step-5"></a>
### Adım 5: Advertising / Görünürlük Kuralları `[BLE]`

Bir cihazın "unbound" mu "bound" mu olduğu, hem taramada gösterilecek listeyi hem de claim isteklerinin sunucu tarafında kabul/reddini belirler.

| Katman | Kural |
| :--- | :--- |
| Firmware (advertising payload) | Manufacturer data içinde açık `deviceCode` (6 byte ASCII) ve 1 byte'lık `claimed` flag'i (`0x00`=unclaimed, `0x01`=claimed) taşınır — bkz. Bölüm 11.7, Bölüm 13 kod örneği |
| SDK/Mobil app | Tarama sonuçlarını filtrelerken `claimed=0x01` olan ve kullanıcının zaten sahip olmadığı cihazları listeden çıkarır (UX katmanı, "defence in depth"'in ilk halkası); `deviceCode`'u model kataloğunda arayarak isim/görsel gösterir |
| GW firmware | `scan_report`'a `deviceCode` ve `claimed` alanlarını ekler (Bölüm 3 Adım 1); kendi filtrelemesini yapmaz, ham veriyi taşır |
| Sunucu (asıl yetkili katman) | Bir `device_claim` isteği geldiğinde, hedef `deviceId` zaten başka bir hesaba bound ise isteği **reddeder** — bu, UI filtresi atlatılsa bile (örn. ham BLE taraması yapan kötü niyetli bir app) claim'in gerçekleşmesini önleyen son savunma hattıdır |

---

<a id="sec-frame-ref"></a>
## 11. Frame/Mesaj Formatı Referansı

GW protokolü, Onloi Smart Lock Protocol'ün **aynı** binary frame yapısını kullanır — yeni bir format icat edilmemiştir. Bu bölüm, genel frame yapısını ve GW modeli için eklenen yeni CMD kodlarını tanımlar.

### 11.1 Genel Frame Yapısı

| Offset | Alan | Boyut | Açıklama |
| :--- | :--- | :--- | :--- |
| `0` | `SOF` | 1 | Sabit `0x4F` ("O") — frame başlangıç işareti |
| `1` | `VER` | 1 | Protokol versiyonu — `0x02` |
| `2` | `MSG_TYPE` | 1 | Bkz. 11.2 |
| `3` | `CMD` | 1 | Bkz. 11.3 |
| `4` | `SEQ` | 2 (BE) | Sıra numarası — replay koruması, RESPONSE'ta REQUEST ile aynı değeri taşır |
| `6` | `PAYLOAD_LEN` | 2 (BE) | PAYLOAD'ın byte uzunluğu (N) |
| `8` | `STATUS` | 1 | Bkz. 11.4 — REQUEST'te `0x00`, RESPONSE'ta sonuç kodu |
| `9` | `TIMESTAMP` | 8 (BE) | Unix ms — cihaz taraflı 0 gönderebilir |
| `17` | `PAYLOAD` | N | CMD'ye özel veri — AUTHENTICATED bağlantılarda AES-256-GCM şifreli (bkz. 11.5) |
| `17+N` | `CRC16` | 2 (BE) | CRC16-CCITT (poly `0x1021`, init `0xFFFF`), SOF'tan PAYLOAD'ın son byte'ına kadar hesaplanır |

### 11.2 MSG_TYPE Değerleri

| Değer | Ad | Kullanım |
| :--- | :--- | :--- |
| `0x01` | REQUEST | İstemci (GW/App) → Cihaz, cevap beklenir |
| `0x02` | RESPONSE | Cihaz → İstemci, bir REQUEST veya COMMAND'a cevap |
| `0x03` | EVENT | Cihaz → İstemci, kendiliğinden gönderilen bildirim (notify) |
| `0x04` | COMMAND | Sunucu/App → Cihaz (GW-relay veya direct), bir eylemi tetikler |

### 11.3 Yeni CMD Kodları (0x70–0x7F Aralığı)

Onloi Smart Lock CMD kataloğu korunur; v2.20 `SET_CLOUD_CONFIG (0x06)` GW kurulumu için de geçerlidir. Local-key modeli için ayrılan aralık:

| CMD | Ad | Amaç | Tanımlandığı Bölüm |
| :--- | :--- | :--- | :--- |
| `0x06` | SET_CLOUD_CONFIG | MQTT host/port/user/pass + deviceSecret NVS'e yazılır; GW HTTPS claim atmaz | Bölüm 2, kilit v2.20 |
| `0x70` | SESSION_INIT | Zaten claimed bir cihazla yeni bir BLE bağlantısını local key'e dayalı ECDH proof ile authenticate eder | Bölüm 5 |
| `0x71` | KEX_INIT | Henüz claimed olmayan bir cihaz/GW ile pre-shared secret olmadan ephemeral ECDH bootstrap yapar | Bölüm 2, Bölüm 3 |
| `0x72` | KEY_DELIVER | Yeni/rotasyonlanmış `localKey`'i mevcut oturum anahtarı altında şifrelenmiş olarak teslim eder (`purpose`: CLAIM/ROTATE) | Bölüm 3, Bölüm 10 |
| `0x73` | UNCLAIM | Cihazın local key'ini ve claimed durumunu temizler (soft reset) | Bölüm 10 |
| `0x78` | BLE_OTA_START | Alt cihaza BLE OTA başlat (unitTarget ESP/STM) | Bölüm 9 / v2.20 |
| `0x79` | BLE_OTA_CHUNK | Firmware parçası (windowed ACK) | Bölüm 9 / v2.20 |
| `0x7A` | BLE_OTA_FINISH | Aktarım bitir + doğrula/apply | Bölüm 9 / v2.20 |
| `0x7B` | BLE_OTA_ABORT | Aktarımı iptal | Bölüm 9 / v2.20 |

### 11.4 STATUS Kodları

| Değer | Ad | Anlamı |
| :--- | :--- | :--- |
| `0x00` | OK | Başarılı |
| `0x01` | AUTH_FAILED | SESSION_INIT/KEX_INIT proof doğrulaması başarısız — yanlış/eksik local key |
| `0x02` | REPLAY_DETECTED | Gelen SEQ, bu bağlantı için beklenen değerden büyük değil |
| `0x03` | ALREADY_CLAIMED | KEX_INIT/CLAIM, zaten claimed bir cihaza uygulanmaya çalışıldı — önce UNCLAIM gerekir |
| `0x04` | NOT_CLAIMED | SESSION_INIT, henüz claimed olmayan bir cihaza gönderildi — önce KEX_INIT+KEY_DELIVER gerekir |
| `0x05` | TIMEOUT | Karşı taraf beklenen sürede yanıt vermedi (bkz. Bölüm 13) |
| `0x06` | BUSY | Cihaz, eşzamanlı bağlantı politikası nedeniyle yeni bir AUTHENTICATED oturum kabul edemiyor (bkz. Bölüm 10) |

### 11.5 Şifreleme Katmanı (AUTHENTICATED Bağlantılarda)

| Bileşen | Değer |
| :--- | :--- |
| Simetrik şifre | AES-256-GCM (128-bit auth tag) |
| Anahtar türetme | `sessionKey = HKDF-SHA256(X25519(myEphPriv, peerEphPub), salt=connNonce, info="onloi-gw-session-v1")` |
| Nonce türetme | `nonce[12] = connNonce[0:12] XOR BE64(SEQ)` — her SEQ için benzersiz, deterministik |
| PAYLOAD yapısı (şifreli frame'lerde) | `ciphertext` (plaintext ile aynı boyut) `‖ authTag(16)` — nonce ayrıca taşınmıyorsa bağlantı context'inden (`connNonce`+`SEQ`) türetilir |
| Local key üretimi | 256-bit, kriptografik güvenli RNG (`esp_fill_random` / `mbedtls_ctr_drbg` veya platform muadili) |

### 11.6 UNCLAIM (0x73) — Referans Frame

#### İstemci → Cihaz (AUTHENTICATED bağlantı üzerinden)

- **Yön:** İstemci → Cihaz
- **CMD:** UNCLAIM `0x73`
- **MSG_TYPE:** REQUEST (`0x01`)

| Alan | Tip | Açıklama |
| :--- | :--- | :--- |
| `reason` | uint8 (şifreli) | `0x01`=kullanıcı talebi, `0x02`=güvenlik politikası (örn. çok sayıda AUTH_FAILED) |

**Frame parse:**

```hex
4F | 02 | 01 | 73 | 00 0F | 00 1D | 00 | 00 00 01 95 4C D9 9E A9 | 51 51 51 51 51 51 51 51 51 51 51 51 01 E7 E7 E7 E7 E7 E7 E7 E7 E7 E7 E7 E7 E7 E7 E7 E7 | 3D C6
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x01` | REQUEST |
| `CMD` | `0x73` | UNCLAIM |
| `SEQ` | `15` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `29` | 29 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `29 byte` | Payload tablosuna bak — AES-GCM şifreli, reason=0x01 (kullanıcı talebi) |
| `CRC16` | `0x3D C6` | CRC16-CCITT (SOF→payload son byte üzerinden) |

#### Cihaz → İstemci

- **Yön:** Cihaz → İstemci
- **CMD:** UNCLAIM `0x73`
- **MSG_TYPE:** RESPONSE (`0x02`)

**Frame parse:**

```hex
4F | 02 | 02 | 73 | 00 0F | 00 1D | 00 | 00 00 01 95 4C D9 9E A9 | 51 51 51 51 51 51 51 51 51 51 51 51 00 2D 2D 2D 2D 2D 2D 2D 2D 2D 2D 2D 2D 2D 2D 2D 2D | 6A A9
```

*(Byte alan dizilimi: `SOF` | `VER` | `TYPE` | `CMD` | `SEQ` | `LEN` | `ST` | `TS` | `PAYLOAD` | `CRC`)*

| Alan | Değer | Açıklama |
| :--- | :--- | :--- |
| `SOF` | `0x4F` | "O" — frame başlangıç işareti |
| `VER` | `0x02` | Protokol versiyonu 2 |
| `MSG_TYPE` | `0x02` | RESPONSE |
| `CMD` | `0x73` | UNCLAIM |
| `SEQ` | `15` | Sıra numarası — reply'de aynı değer döner |
| `PAYLOAD_LEN` | `29` | 29 byte payload |
| `STATUS` | `0x00` | 0x00 = OK |
| `TIMESTAMP` | `8 byte` | Unix ms — cihaz gönderirken 0 gönderebilir |
| `PAYLOAD` | `29 byte` | Payload tablosuna bak — AES-GCM şifreli, result=0x00 |
| `CRC16` | `0x6A A9` | CRC16-CCITT (SOF→payload son byte üzerinden) |

> **Not:** Başarılı UNCLAIM sonrası cihaz `claimed=0x00` flag'iyle advertise etmeye döner (bkz. Bölüm 10 Adım 5, Bölüm 13).

### 11.7 Advertising / Manufacturer Data Formatı

Hem GW hem alt cihazlar, BLE bağlantısı kurulmadan (pasif tarama sırasında) da tanınabilir olmalı — mobil app'in taranan listede cihazın adını/görselini gösterebilmesi için buna ihtiyaç vardır. Bu yüzden tüm Onloi cihazları (GW dahil), advertising paketinin **Manufacturer Specific Data** alanında aşağıdaki sabit yapıyı yayınlar:

| Offset | Alan | Boyut | Açıklama |
| :--- | :--- | :--- | :--- |
| `0` | `signature` | 2 | Sabit `0x4F 0x4B` ("OK") — Onloi cihazı imzası, `is_onloi` tespiti bundan yapılır |
| `2` | `deviceCode` | 6 | ASCII model kodu (örn. `OK0310`, GW için `OKGWX1`) — **açık (şifresiz)** yayınlanır |
| `8` | `claimed` | 1 | `0x00` = unclaimed, `0x01` = claimed (bkz. Bölüm 10 / Bölüm 13) |

> **Not — Neden `deviceCode` açık taşınabiliyor, `deviceId` taşınamıyor:** `deviceCode` bir *modele* aittir (aynı model üretilen tüm cihazlarda birebir aynıdır) — dolayısıyla açıkta yayınlanması tek bir fiziksel cihazı deşifre etmez, sadece "bu bir Onloi kilidi/sensörü" bilgisini verir. `deviceId` ise cihaza özel benzersiz bir seri numarasıdır; bunun advertising'de açık taşınması, pasif dinleyen birinin belirli bir cihazı (ve dolayısıyla sahibini) konumsal olarak takip edebilmesine yol açardı. Bu yüzden `deviceId` yalnızca kurulmuş (ve ECDH ile şifrelenmiş) bir bağlantı üzerinden KEX_INIT/SESSION_INIT ile paylaşılır (bkz. Bölüm 2 Adım 3, Bölüm 5 Adım 2).

> **Not:** Bu format sayesinde GW, `scan_report`'a (Bölüm 3 Adım 1) `deviceCode`'u hiç bağlanmadan ekleyebilir; mobil app da GW'yi ilk kurulumda ararken (Bölüm 2 Adım 1) aynı şekilde bağlanmadan önce hangi GW modeliyle karşı karşıya olduğunu görebilir.

---

<a id="sec-led"></a>
## 12. Donanım Göstergeleri (LED)

Mevcut GW LED durumları korunur; alt cihaz claim/pairing durumları için ek kombinasyonlar tanımlanır (üründe ayrı bir LED yoksa, aynı LED üzerinde farklı yanıp sönme desenleriyle ayırt edilir).

### 12.1 GW LED Durumları (Değişmedi)

| LED | Durum | Anlamı |
| :--- | :--- | :--- |
| 🔵 Mavi (yanıp sönen) | Kurulum bekleniyor | Telefondan GW'ye bağlanılıp Wi-Fi bilgisi girilmeli (Bölüm 2) |
| 🟡 Sarı (yanıp sönen) | Bağlanılıyor | Wi-Fi & MQTT'ye bağlanılıyor |
| 🟢 Yeşil (sabit) | Hazır | İnternet ve MQTT bağlantısı başarılı, sistem hazır |
| 🔴 Kırmızı | Hata | Wi-Fi şifresi yanlış veya internet yok |

### 12.2 Alt Cihaz LED Durumları (Yeni)

| LED | Durum | Anlamı |
| :--- | :--- | :--- |
| 🔵 Mavi (yanıp sönen, hızlı) | Unclaimed / Keşfedilebilir | Cihaz, KEX_INIT bekliyor — advertising `claimed=0x00` |
| 🟣 Mor (2 kısa yanıp sönme) | Claim İşlemi Devam Ediyor | KEX_INIT/KEY_DELIVER akışı sürüyor |
| 🟢 Yeşil (1 kısa yanıp sönme) | Claim Başarılı | KEY_DELIVER RESPONSE `0x00` alındı, `claimed=0x01`'e geçildi |
| 🔴 Kırmızı (1 kısa yanıp sönme) | Auth Başarısız | SESSION_INIT/KEX_INIT `STATUS: AUTH_FAILED` döndü — bağlantı Bölüm 13'teki timeout ile kesilecek |
| ⚪ Beyaz (sabit, kısa süreli) | Unclaim Edildi | UNCLAIM başarıyla işlendi, cihaz fabrika-benzeri (ama Wi-Fi hariç) durumuna döndü |

> **Not (seri üretim/Production versiyonu):** Ayrı Wi-Fi ve BLE LED'leri olan modellerde GW durumları Wi-Fi LED'inde, alt cihaz claim durumları ilgili cihazın kendi (genelde tek) LED'inde gösterilir.

---

<a id="sec-firmware"></a>
## 13. Gömülü (Firmware) Taraf İçin Bağlantı ve Yetkilendirme Rehberi

Bu bölüm, alt cihazın (ve gerekirse GW'nin) firmware'ini yazan gömülü yazılım mühendisine hitap eder. Kod örnekleri ESP-IDF/NimBLE tarzı gerçekçi API isimleri kullanır; derlenebilir tam bir program değildir ama mantıksal akışı doğrudan projeye uyarlanabilecek netlikte yansıtır.

<a id="fw-step-1"></a>
### Adım 1: Peer Context ve Durum Makinesi `[Firmware]`

"Soft-level eşleştirme" sonrası firmware ne yapmalı: Cihaz, GATT bağlantısı kurulduğunda gelen tarafın (GW mi, telefon mu, hiç tanınmayan biri mi olduğunu) **BLE seviyesinde ayırt edemez** — sadece uygulama seviyesi handshake mesajının (SESSION_INIT) doğru local key ile şifrelenip şifrelenmediğine bakarak karar verir. Durum makinesi: `UNAUTHENTICATED → (geçerli SESSION_INIT alındı) → AUTHENTICATED → (komut/notify serbest)`.

Her bağlantı (connection handle) için bir `peer_ctx_t` tutulur — bu, aynı anda birden fazla bağlantı (GW + N telefon) yönetimini de çözer: her biri kendi state, session_key ve son SEQ'ini kendi struct'ında taşır.

```c
typedef enum {
    PEER_STATE_UNAUTHENTICATED = 0,  /* Baglandi ama local key ile dogrulanmadi */
    PEER_STATE_AUTHENTICATED   = 1,  /* SESSION_INIT/KEX_INIT basarili, session_key hazir */
} peer_state_t;

typedef struct {
    uint16_t      conn_handle;       /* NimBLE baglanti tanitcisi */
    peer_state_t  state;
    uint8_t       peer_eph_pub[32];  /* Karsi tarafin X25519 public key'i */
    uint8_t       session_key[32];   /* HKDF cikisi -- sadece AUTHENTICATED'te gecerli */
    uint8_t       conn_nonce[8];
    uint16_t      last_seq;          /* Replay korumasi */
    int64_t       connected_at_ms;
    esp_timer_handle_t unauth_timer;
    bool          unauth_timer_armed;
} peer_ctx_t;

/* GW + N telefon ayni anda baglanabilir (Politika A, bkz. Bolum 10 Adim 4).
   Politika B (tek aktif baglanti) secilirse MAX_PEERS=1 yapip yeni istekleri
   STATUS_BUSY (0x06) ile reddetmek yeterlidir. */
#define MAX_PEERS 4
static peer_ctx_t s_peers[MAX_PEERS];
```

---

<a id="fw-step-2"></a>
### Adım 2: GATT Connect/Disconnect — Peer Context Yaşam Döngüsü `[Firmware]`

Yeni bir GATT bağlantısı geldiğinde bir peer context ayrılır ve UNAUTHENTICATED olarak başlatılır; bağlantı koptuğunda context serbest bırakılır.

```c
static peer_ctx_t *peer_ctx_alloc(uint16_t conn_handle) {
    for (int i = 0; i < MAX_PEERS; i++) {
        if (s_peers[i].conn_handle == 0) {
            memset(&s_peers[i], 0, sizeof(peer_ctx_t));
            s_peers[i].conn_handle = conn_handle;
            s_peers[i].state = PEER_STATE_UNAUTHENTICATED;
            s_peers[i].connected_at_ms = esp_timer_get_time() / 1000;
            return &s_peers[i];
        }
    }
    return NULL;  /* MAX_PEERS dolu -- yeni GATT connect STATUS_BUSY ile reddedilecek */
}

static void peer_ctx_free(uint16_t conn_handle) {
    for (int i = 0; i < MAX_PEERS; i++) {
        if (s_peers[i].conn_handle == conn_handle) {
            unauth_timeout_disarm(&s_peers[i]);
            memset(&s_peers[i], 0, sizeof(peer_ctx_t));
            break;
        }
    }
}

static int gap_event_handler(struct ble_gap_event *event, void *arg) {
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            uint16_t conn_handle = event->connect.conn_handle;
            peer_ctx_t *ctx = peer_ctx_alloc(conn_handle);
            if (!ctx) {
                ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                break;
            }
            unauth_timeout_arm(ctx);   /* bkz. 13.7 */
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        peer_ctx_free(event->disconnect.conn.conn_handle);
        break;
    default:
        break;
    }
    return 0;
}
```

---

<a id="fw-step-3"></a>
### Adım 3: SESSION_INIT İşleme `[Firmware]`

GATT connect callback → bağlantı kaydı oluştur (state=UNAUTHENTICATED) → SESSION_INIT write geldiğinde local key ile doğrula → başarılıysa state=AUTHENTICATED yap ve ECDH'den türetilmiş session key'i bu bağlantı için sakla → bundan sonraki her notify/write işleminde bu session key kullanılır.

```c
/* Gelen SESSION_INIT (0x70) REQUEST frame'ini isler.
   Cihaz karsi tarafin kim oldugunu (GW mi telefon mu) hic bilmez;
   sadece proof'un gecerli local_key ile uretilip uretilmedigine bakar. */
static void handle_session_init(peer_ctx_t *ctx, const onloi_frame_t *frame) {
    const uint8_t *peer_eph_pub = frame->payload;               /* [0:32]  */
    const uint8_t *conn_nonce   = frame->payload + 32;           /* [32:40] */
    const uint8_t *proof        = frame->payload + 40;           /* [40:56] */

    uint8_t hmac_input[32 + 8 + DEVICE_ID_LEN];
    uint8_t expected_proof[32];
    memcpy(hmac_input, peer_eph_pub, 32);
    memcpy(hmac_input + 32, conn_nonce, 8);
    memcpy(hmac_input + 40, g_device_id, DEVICE_ID_LEN);

    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                     g_local_key, sizeof(g_local_key),
                     hmac_input, sizeof(hmac_input), expected_proof);

    if (memcmp(proof, expected_proof, 16) != 0) {
        send_response(ctx, CMD_SESSION_INIT, STATUS_AUTH_FAILED, NULL, 0);
        return;   /* state UNAUTHENTICATED'te kalir -- 13.7'deki timer hala aktif */
    }

    /* Proof dogru: bu baglantiya ozel ephemeral X25519 anahtar ciftini uret,
       ECDH ile ortak secret'i hesapla, HKDF ile session_key turet. */
    uint8_t my_eph_priv[32], my_eph_pub[32], shared_secret[32];
    x25519_generate_keypair(my_eph_priv, my_eph_pub);
    x25519_scalarmult(shared_secret, my_eph_priv, peer_eph_pub);
    hkdf_sha256(conn_nonce, 8, shared_secret, 32,
                (const uint8_t *)"onloi-gw-session-v1", 20,
                ctx->session_key, 32);

    memcpy(ctx->peer_eph_pub, peer_eph_pub, 32);
    memcpy(ctx->conn_nonce, conn_nonce, 8);
    ctx->last_seq = frame->seq;
    ctx->state = PEER_STATE_AUTHENTICATED;
    unauth_timeout_disarm(ctx);

    uint8_t resp_payload[48];
    memcpy(resp_payload, my_eph_pub, 32);
    hmac_sha256_truncated(ctx->session_key, my_eph_pub, 32, conn_nonce, 8,
                           resp_payload + 32, 16);
    send_response(ctx, CMD_SESSION_INIT, STATUS_OK, resp_payload, sizeof(resp_payload));
}
```

---

<a id="fw-step-4"></a>
### Adım 4: Notification/Indication Yayınlama Kuralı `[Firmware]`

Cihaz, characteristic notify/indicate göndermeden önce, o bağlantının AUTHENTICATED state'te olup olmadığını kontrol etmelidir. UNAUTHENTICATED bir bağlantıya asla EVENT/notify gönderilmez — bu, henüz doğrulanmamış bir dinleyiciye bilgi sızdırmayı önler.

```c
/* Her GATT notify/indicate yayinlamadan once cagrilir -- prensip:
   sadece AUTHENTICATED baglantilar EVENT alabilir. */
static bool peer_can_receive_notify(const peer_ctx_t *ctx) {
    return ctx != NULL && ctx->state == PEER_STATE_AUTHENTICATED;
}

void onloi_notify_event(uint8_t cmd, const uint8_t *plain_payload, size_t len) {
    for (int i = 0; i < MAX_PEERS; i++) {
        peer_ctx_t *ctx = &s_peers[i];
        if (!peer_can_receive_notify(ctx)) {
            continue;   /* UNAUTHENTICATED baglantilara asla EVENT gonderilmez */
        }
        uint8_t nonce[12], ciphertext[MAX_PAYLOAD], tag[16];
        derive_nonce(ctx->conn_nonce, ctx->last_seq + 1, nonce);
        aes_gcm_encrypt(ctx->session_key, nonce, plain_payload, len, ciphertext, tag);

        onloi_frame_t frame;
        build_frame(&frame, MSG_TYPE_EVENT, cmd, ++ctx->last_seq,
                    STATUS_OK, ciphertext, len, tag);
        gatt_send_notification(ctx->conn_handle, &frame);
    }
}
```

---

<a id="fw-step-5"></a>
### Adım 5: Replay/Nonce Kontrolü `[Firmware]`

Gelen her frame'in SEQ alanı, o peer context'te tutulan son SEQ'ten büyük olmalıdır; değilse frame reddedilir.

```c
static bool seq_is_fresh(peer_ctx_t *ctx, uint16_t incoming_seq) {
    /* uint16 taşması (wraparound) için işaretli fark kullanılır */
    int16_t diff = (int16_t)(incoming_seq - ctx->last_seq);
    if (diff <= 0) {
        return false;   /* eski veya tekrarlanan SEQ -- STATUS_REPLAY_DETECTED */
    }
    ctx->last_seq = incoming_seq;
    return true;
}

/* Her gelen frame'in en basinda cagrilir. */
static int on_frame_received(peer_ctx_t *ctx, onloi_frame_t *frame) {
    if (ctx->state == PEER_STATE_AUTHENTICATED && !seq_is_fresh(ctx, frame->seq)) {
        send_response(ctx, frame->cmd, STATUS_REPLAY_DETECTED, NULL, 0);
        return -1;
    }
    return dispatch_frame(ctx, frame);
}
```

---

<a id="fw-step-6"></a>
### Adım 6: Advertising Davranışı `[Firmware]`

Manufacturer data, sabit `deviceCode` (model kodu) ve cihazın `claimed` durumuna göre değişen 1 byte'lık bir "bound" flag'i taşır (bkz. Bölüm 11.7). `deviceCode` modele özel olduğu için açık taşınır; bu sayede mobil app/GW, cihaza bağlanmadan sadece pasif tarama ile onun model adını/görselini gösterebilir.

```c
/* deviceCode modelin ROM'una gomulu sabit bir ASCII kod, ornegin "OK0310".
   claimed flag'i manufacturer data'nin son byte'ina yazilir. */
static void update_advertising_data(void) {
    uint8_t mfg_data[9] = {
        0x4F, 0x4B,                              /* "OK" -- Onloi imzasi */
        g_device_code[0], g_device_code[1],      /* deviceCode[0:6] -- acik, modele ozel */
        g_device_code[2], g_device_code[3],
        g_device_code[4], g_device_code[5],
        g_claimed ? 0x01 : 0x00,                 /* claimed flag */
    };

    struct ble_hs_adv_fields fields = {0};
    fields.mfg_data = mfg_data;
    fields.mfg_data_len = sizeof(mfg_data);
    fields.name = (uint8_t *)g_ble_device_name;
    fields.name_len = strlen(g_ble_device_name);
    fields.name_is_complete = 1;
    ble_gap_adv_set_fields(&fields);

    /* ESP-IDF/Bluedroid stack kullaniliyorsa muadili:
       esp_ble_gap_config_adv_data(&adv_data); */
}

/* CLAIM/UNCLAIM sonrasi cagrilir -- Bolum 10 Adim 5. */
void on_claim_state_changed(bool claimed) {
    g_claimed = claimed;
    update_advertising_data();
    ble_gap_adv_stop();
    ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                       &adv_params, gap_event_handler, NULL);
}
```

---

<a id="fw-step-7"></a>
### Adım 7: UNAUTHENTICATED Bağlantıların Timeout ile Kesilmesi `[Firmware]`

Belirli bir süre (5 saniye) içinde geçerli SESSION_INIT/KEX_INIT gelmezse bağlantı firmware tarafından otomatik kesilir (DoS/boşta bağlantı önleme).

```c
#define UNAUTH_TIMEOUT_MS 5000

static void unauth_timeout_cb(void *arg) {
    peer_ctx_t *ctx = (peer_ctx_t *)arg;
    if (ctx->state == PEER_STATE_UNAUTHENTICATED) {
        /* 5 saniyede gecerli SESSION_INIT/KEX_INIT gelmedi --
           DoS/bosta baglanti onleme amaciyla baglantiyi kes. */
        ble_gap_terminate(ctx->conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static void unauth_timeout_arm(peer_ctx_t *ctx) {
    const esp_timer_create_args_t args = {
        .callback = unauth_timeout_cb,
        .arg = ctx,
        .name = "onloi_unauth_to",
    };
    esp_timer_create(&args, &ctx->unauth_timer);
    esp_timer_start_once(ctx->unauth_timer, UNAUTH_TIMEOUT_MS * 1000);
    ctx->unauth_timer_armed = true;
}

static void unauth_timeout_disarm(peer_ctx_t *ctx) {
    if (ctx->unauth_timer_armed) {
        esp_timer_stop(ctx->unauth_timer);
        esp_timer_delete(ctx->unauth_timer);
        ctx->unauth_timer_armed = false;
    }
}
```

> **Not:** Bu 7 adım birlikte, Bölüm 1b'de savunulan tasarım kararının firmware karşılığını oluşturur: cihaz hiçbir zaman "kiminle konuştuğunu" bilmek zorunda değildir; sadece "doğru anahtarla mı konuşuluyor" sorusuna güvenli ve tutarlı bir şekilde cevap verir.
