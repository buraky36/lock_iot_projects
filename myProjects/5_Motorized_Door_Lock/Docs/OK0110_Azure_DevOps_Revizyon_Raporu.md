# OK0110 Motorlu Kapı Kilidi — Donanım Revizyon ve Geliştirme Raporu (Azure DevOps)

- **Proje:** `OK0110 — Motorized Door Lock (5_Motorized_Door_Lock)`
- **Ürün Kodu:** `OK0110`
- **Rapor Tarihi:** `15.12.2026`
- **Kapsam:** V1 / V2.01 Baseline → V3.0 Ultra-Low-Power Donanım Revizyonu, Şematik/BOM Doğrulamaları ve Çoklu PC Remote Senkronizasyonu
- **Azure DevOps Tags:** `Hardware`, `OK0110`, `V2.01`, `V3.0`, `KiCad`, `Altium`, `Ultra-Low-Power`, `Remote-Sync`

> **Not:** Bu rapor; V2.01 KiCad baseline projesi, V3.0 `KiCad_Ref` şemaları, `lock_iot_projects` Git deposu geçmişi ve **12.12.2026** tarihli 10 sayfalık Altium şematik çıktısı (`Schematic Prints(=VariantName).PDF`) esas alınarak hazırlanmıştır. 12.12.2026 sonrasında Remote çalışma ortamında yapılan ek şema/PCB değişiklikleri senkronize edildiğinde bu rapora eklenebilir.

---

## Yönetici Özeti (Executive Summary)

**OK0110 Motorlu Kapı Kilidi** donanımı, pilli çalışma ömrünü maksimize etmek, V2.01 revizyonunda tespit edilen kritik elektriksel ve kaçak akım hatalarını gidermek, BOM maliyetini düşürmek ve çoklu bilgisayar arasında senkron geliştirme altyapısı kurmak amacıyla **V2.01 (KiCad)** mimarisinden **V3.0 (Altium)** mimarisine revize edilmiştir:

1. **Ultra-Low-Power Dönüşüm:** Ana işlemci `STM32G070CBT6` yerine önce `STM32U083` ailesi analiz edilmiş, nihai Altium V3.0 tasarımında **`STM32L072CBU6`** (UFQFPN-48, dahili USB destekli ULP MCU) ile devam edilmiştir. 3.3 V buck regülatör ise `AP63300WU-7` (`22 µA`) → `AP63203WU` → **`TI TPS62902RPJR`** (`4 µA`, 2 A, `VSET` 0 µA FB) seviyesine iyileştirilmiştir.
2. **Güç, Şarj ve Pil Güvenliği:** 2S Li-ion şarj katındaki `CN3302` high-side sürücü hatası (`AO4468` N-ch → P-ch `Q4` + `Q5 PJA3404_R1_00001`) giderilmiş, **`BQ29200DRBR`** ile otomatik pasif hücre dengeleme + aşırı gerilim kesme (`CHG_OV_TRIP`) ve `Q2/Q3` ile sıfır kaçaklı pil ADC ölçümü (`Zero-Leakage Battery ADC Sense`) eklenmiştir. Güç/şarj Schottky diyotları `PMEG4020ER_115` (`40 V / 2 A`) ile güncellenmiştir.
3. **Alt Sistem ve Maliyet Optimizasyonları:** Dokunmatik katı 12 kanallı `TSM12M` yerine 3 butonlu **`TS06`** (`~8 µA` IDLE) yapısına geçilmiş; hazır `RFM300W-433S2` yerine ayrık **868 MHz `CMT2300A-EQR`** + `PCB_ANT` tasarlanmış; `+5 V` `XTP2201` LDO iptal edilerek 3× **`WS2812B2020`** doğrudan `+3V3` üzerinden sürülmüş; tüm yük anahtarları `AP22802AW5-7` yerine 4× **`AP22814AW5-7`** ile güncellenmiştir.
4. **Çoklu PC Remote Senkronizasyonu:** İki farklı bilgisayar arasında kesintisiz ve çakışmasız çalışabilmek için proje **Remote** ortamında açılarak senkron geliştirme düzeni kurulmuş ve `lock_iot_projects` Git deposu ile arşivlenmiştir.

---

## Mimari ve Bileşen Revizyon Karşılaştırma Tablosu (V2.01 → V3.0)

| Alt Sistem | V2.01 (KiCad — Eylül 2026) | V3.0 Ara Revizyon (28 Kas – 3 Ara) | V3.0 Son Hal (Altium / Remote — 12 Ara) |
| :--- | :--- | :--- | :--- |
| **Ana MCU** | `STM32G070CBT6` (LQFP48) | `STM32U083` (48-pin → 64-pin analizi) | **`STM32L072CBU6`** (UFQFPN48, ULP + Native USB) |
| **BLE / Wi-Fi** | `ESP32-C6-WROOM-1-N4` | `ESP32-C6-MINI-1-N4` + `AP22802` güç kapılama | **`ESP32-C6-MINI-1-N4`** + **`AP22814AW5-7`** + `Q7/Q8` DTR/RTS + `J6` debug |
| **3.3 V Regülatör** | `AP63300WU-7` (`47 pF` BST hatalı) | `AP63203WU` (`22 µA`, `100 nF` BST) | **`TI TPS62902RPJR`** (`4 µA`, 2 A, `VSET` 0 µA FB) |
| **2S Şarj & Balance** | `CN3302` + `WSD3045DN` (Balance yok, HDRV hatalı) | `CN3302` (P-ch HDRV) + `BQ29200DRBR` balance/OV | **`CN3302`** (`Q4` P-ch + `Q5 PJA3404`) + **`BQ29200DRBR`** + **`PMEG4020ER_115`** (`40 V / 2 A`) |
| **Pil Voltaj Ölçümü** | Sürekli bağlı gerilim bölücü (kaçak akım) | `Q4/Q5` anahtarlamalı `0 µA` bölücü | **`Q2/Q3` Zero-Leakage Battery ADC Sense** (düzeltilmiş) |
| **Motor & Enkoder** | `DRV8874PWPR` (`PB13` ADC hatası) + sürekli `+VSW` enkoder | `DRV8874PWPR` + `M_nSLEEP` anahtarlamalı `3.3 V` enkoder | **`DRV8874PWPR`** (`IPROPI → PA0` ADC) + **2-pin motor (`J2`), enkoder kaldırıldı** |
| **Dokunmatik** | `TSM12M` (12 kanal, `100 kΩ` I2C pull-up hatası) | **`TS06`** (6 kanal / 3 buton, IDLE `~8 µA`) | **`TS06`** (`EP` GND düzeltildi, `HL1–HL3` pad, yazılım notu şemada) |
| **İvmeölçer** | `LIS3DHTR` (`100 kΩ` I2C pull-up) | `LIS3DHTR` (`0x19` 0 µA strapping, `4.7 K` I2C) | **`LIS3DHTR`** (`INT1/INT2` → `PB4/PB5`, `RES → GND`, `4.7 K` I2C) |
| **RF Alt Sistemi** | `RFM300W-433S2` (433 MHz hazır modül) | 433 / 868 MHz mimari değerlendirme | **868 MHz ayrık `CMT2300A-EQR`** + `26 MHz` kristal + L/C matching + `PCB_ANT` |
| **RGB LED & +5 V** | 3× `IN-PI22` + `XTP2201` `+5 V` LDO (3.3 V seviye riski) | — | **3× `WS2812B2020`** (`RGB.SchDoc`), doğrudan **`+3V3`** (`+5 V` LDO iptal) |
| **Ses (Audio)** | `AP23341` + `PAM8302AAS` + `AP22802` | `PAM8302` GND hatası tespit edildi | **`AP23341` + `PAM8302AASCR`** (GND düzeltildi, `SBT → SD`) + **`AP22814AW5-7`** |
| **Yük Anahtarları** | 3× `AP22802AW5-7` (Obsolete/NRND) | Alternatif analizi (`AP22814` / `TPS22917`) | **4× `AP22814AW5-7`** (`BLE`, `RF`, `Voice`, `FingerPrint`) |
| **USB Veri Yolu** | USB-C → Özel UART/DTR/RTS | USB-C → `ESP32-C6` native USB | **USB-C → `STM32L072` (`PA11/PA12`)**, `ESP32` USB opsiyonel (`DNP`) |

---

## Kronolojik İş Paketleri ve Azure DevOps Task Listesi

### Faz 1 — V1 / V2.01 Baseline Tasarımı ve Üretim Çıktıları (Mart – Eylül 2026)
- **State:** `Done`
- **Deliverables:** `../Hardware/OK0110_Motorlu Ev Kapı Kilidi_V2_01/`, `../Hardware/OK0110_Motorlu Ev Kapı Kilidi_V2_01/schematic_final_2026-09-15/README_FINAL_SCHEMATIC_AND_PCB_PLAN.md`
- **Tamamlanan İşler:**
  - Erken V1/V2 revizyonundan (`ESP32-C3`, `BQ25887`, `TC118S`) V2.01 mimarisine (`STM32G070CBT6` + `ESP32-C6-WROOM-1-N4` + `DRV8874` + `CN3302`) geçildi.
  - `15.09.2026` tarihinde şematik baseline donduruldu (`OK0110_V2_01_Schematic_FINAL_2026-09-15.pdf`); `CN3302` devresindeki çift `AO4468` yerine tek `WSD3045DN` dual MOSFET'e geçildi.
  - KiCad üzerinde **6 katmanlı PCB** (`47.6 × 50.3 mm`, 140 footprint, 2666 yol, 313 via) çizilip JLCPCB Gerber, BOM, CPL (`positions.csv`) ve 3D STEP çıktıları üretildi.

---

### Faz 2 — V3.0 Ön Araştırma, Bileşen Optimizasyonu ve Rakip Ürün Analizi (21 Kasım 2026)
- **State:** `Done`
- **Tamamlanan Task'lar:**
  - **Task 2.1 — Dokunmatik Sensör Revizyonu (`TSM12 → TS06`):** 12 kanallı `TSM12` yerine 3 butonlu pilli tasarıma uygun **`ADSemiconductor TS06`** (`SRBIAS = 2 MΩ` ile IDLE modda `~8 µA`) seçildi (`TS04P` ve `3× TS01S` yüksek akım tüketimi nedeniyle elendi). Pasif şematik tasarımı (`CS1/ID_SEL → 10 kΩ GND` ile `0x69` I2C adresi, `R_B = 510 kΩ`, `R_SB = 2 MΩ`, `CS2–CS4` `1 kΩ + 10 pF`) ve yazılım ekibi aktarım notu hazırlandı.
  - **Task 2.2 — Motor, Sürücü ve Enkoder Analizi:** `20GA130` 6 V DC redüktörlü motor test edildi (boşta `~230 mA`, sıkıştırmada `~450 mA`). `DRV8874PWPR` vs. `MP6508` karşılaştırıldı; `2× SC2402` Hall enkoderinin sürekli beslenmesi durumunda `~2.8 mA` çekerek 850 mAh pili ~12 günde tüketeceği kritik risk olarak belirlendi.
  - **Task 2.3 — 2S Pil Güvenliği, Load Switch ve Rakip İncelemesi:** BMS'siz 2S `18350` (`850 mAh`, `0.85 A` maks. deşarj) için hücre dengeleme ve aşırı gerilim koruması zorunlu kılındı; `AP22802AW5-7` Obsolete/NRND olduğu için `AP22814AW5-7` / `TPS22917` alternatifleri çıkarıldı; rakip ürün (`TPS62745`, `MP6508`, `2× 18350` orta uçlu BMS) incelendi.

---

### Faz 3 — V2.01 Teknik Denetimi, Ultra-Low-Power MCU Seçimi ve KiCad Referans Modülleri (25–28 Kasım 2026)
- **State:** `Done`
- **Deliverables:** `../Hardware/OK0110_Motorized_Door_Lock_V3.0/KiCad_Ref/`
- **Tamamlanan Task'lar:**
  - **Task 3.1 — V2.01 Şematik/PCB/BOM Hata Denetimi:** V2.01'deki kritik hatalar ve kaçak akım noktaları raporlandı:
    - `AP63300WU-7` bootstrap kapasitörünün `47 pF` olması (`100 nF` olmalı)
    - `DRV8874 IPROPI` çıkışının ADC kanalı olmayan `PB13` pinine bağlı olması
    - `I2C1` pull-up dirençlerinin `100 kΩ` olması (`4.7 kΩ` olmalı)
    - `CN3302 HDRV` pininde P-MOSFET yerine N-ch `AO4468` kullanımı ve USB girişinde `1 A` diyot kullanımı
    - RGB LED `+5 V` besleme / `3.3 V` veri seviye uyumsuzluğu ve enkoder `+VSW` (`8.4 V`) besleme riski
    - Uyku kaçakları (`DRV8874 VREF` bölücü ~30 µA, `BAT_MID` bölücü ~6.4 µA, sürekli beslenen enkoder)
  - **Task 3.2 — ULP MCU ve I/O Bütçesi Analizi:** Pilli cihaz için uygun olmayan `STM32G070` yerine ultra-low-power STM32 ailesi (Stop 2 `<1 µA`, donanımsal AES, maliyet) analiz edildi ve toplam I/O ihtiyacı çıkarıldı.
  - **Task 3.3 — ERC Doğrulamalı 4 Referans Şematik Bloğunun Çizilmesi (KiCad 10, 0 ERC Hatası + PDF Kontrol):**
    - `Motor_Driver_DRV8874.kicad_sch`: `M_nSLEEP` ile `<1 µA` uyku, `R4 = 2.2 K 1%` (`I_TRIP ≈ 3.33 A`), `1.6 kHz` RC filtreli `M_IPROPI_ADC`, anahtarlamalı `3.3 V` enkoder beslemesi.
    - `Power_Input_Charger.kicad_sch`: USB-C ESD/TVS + `VBUS_DETECT`, `CN3302` P-MOSFET `HDRV` düzeltmesi (`1.0 A`), `BQ29200DRBR` 2S pasif balancing + `>4.30 V` OV kesme, Diode-OR `VSYS`, sabit `3.3 V` buck (`100 nF` BST düzeltmesi), `0 µA` anahtarlamalı `BAT_ADC`.
    - `Accelerometer_LIS3DH.kicad_sch`: `0x19` (`0 µA` strapping), `4.7 K` I2C pull-up, bağımsız `ACC_INT1` / `ACC_INT2`.
    - `ESP32_C6_MINI.kicad_sch`: `ESP32-C6-MINI-1-N4`, yük anahtarı ile `<1 µA` uyku, `32.768 kHz` kristal, native USB `IO12/IO13`.

---

### Faz 4 — Uyandırma Mimarisi, Çift Yönlü MCU↔ESP32 Reset/Programlama, 4 µA Regülatör ve Kapsamlı Şematik/BOM Denetimi (30 Kasım – 3 Aralık 2026)
- **State:** `Done`
- **Deliverables:** `../Hardware/OK0110_Motorized_Door_Lock_V3.0/KiCad_Ref/MCU_STM32U083.kicad_sch`, `../Hardware/OK0110_Motorized_Door_Lock_V3.0/`
- **Tamamlanan Task'lar:**
  - **Task 4.1 — `LIS3DH` Elle Döndürme & 4× Knock-Knock Donanım Doğrulaması:** `INT1` (elle döndürme) + `INT2` (HPF Single-Click ile 4× darbe uyandırma, `100 Hz LP ≈ 10 µA`), `VDD`/`VDD_IO` sürekli besleme (back-powering önleme), `RES → GND` ve I2C open-drain kaçak analizi tamamlandı.
  - **Task 4.2 — Karşılıklı Reset ve ESP32 → STM32 OTA Programlama Devresi:** `MCU_STM32U083` şeması çizildi ve `ESP32_C6_MINI` güncellendi; `ESP32` kapalıyken geri besleme yapmaması için open-drain MOSFET izolasyonlu çift yönlü reset (`STM32 ↔ ESP32`) ve `BOOT0`/`NRST` kontrollü UART ROM bootloader programlama hattı kuruldu.
  - **Task 4.3 — 3.3 V Buck Regülatör Optimizasyonu (`AP63203WU → TI TPS62902RPJR`):** Bekleme tüketimini `~39 µA` → `~21 µA` seviyesine çekip bekleme pil ömrünü ~2× artıran **`TI TPS62902RPJR`** (`4 µA`, 2 A, `VSET` tek dirençle `0 µA` FB kaçağı) seçildi ve projeye uygulandı.
  - **Task 4.4 — 9 Sayfalık V3.0 Şematik, ERC ve 181 Komponentlik BOM Denetimi (3 Aralık):**
    - 48-pin `STM32U083CCU6` pin bütçesi darlığı raporlandı.
    - 9 kritik şematik bağlantı hatası (`PAM8302` GND, `Q2` BAT_ADC, `R21 100R` `0402` güç riski, `+VSYS` kopukluğu, `LIS3DH INT1/2`, `TS06 EP`, `J?` parmak izi, LED dirençleri) ve BOM/Footprint uyumsuzlukları (`R6/R75` yanlış MPN, `Touch`/`RF` `0402↔0603` kılıf çakışmaları, `BQ29200` eksik parametreler) tespit edildi; SPICE / TI WEBENCH simülasyon yol haritası çıkarıldı.

---

### Faz 5 — Altium V3.0 Revizyonlarının Tamamlanması (4 – 12 Aralık 2026)
- **State:** `Done`
- **Referans Çıktılar:** `Schematic Prints(=VariantName).PDF` (12.12.2026, 10 sayfa), `OK0110_STM32_Pin_Tablosu_SonHal.pdf`
- **Tamamlanan Task'lar:**
  - **Task 5.1 — MCU & Pin Bütçesi Finalizasyonu (`STM32L072CBU6`):**
    - `STM32L072CBU6` (UFQFPN-48, ultra-low-power + donanımsal USB) işlemcisine geçildi; tüm 10 alt şematik sayfasının pin atamaları `MAIN.SchDoc` üzerinde bağlandı.
    - USB-C `D+/D-` hatları `22 R` (`R46/R47`) üzerinden doğrudan `STM32L072` (`PA11/PA12`) pinlerine bağlandı (`ESP32-C6` USB hatları `R48/R49 DNP` opsiyonel bırakıldı).
    - Motor konnektörü (`J2`) 2-pin motor çıkışına (`M1/M2`) sadeleştirilip harici enkoder hatları çıkarıldı; `DRV8874 IPROPI` çıkışı doğru ADC pini olan `PA0`'a bağlandı.
  - **Task 5.2 — Güç, Şarj ve Koruma Revizyonları (`Power.SchDoc` & `MAIN.SchDoc`):**
    - `TPS62902RPJR` (`R12 = 249 K`, `R13 = 40.2 K`, `L1 = 1 µH`), `BQ29200DRBR` 2S balance + `CHG_OV_TRIP` (`Q6`) kesme devresi ve `CN3302` (`Q4` P-MOSFET HDRV + `Q5 PJA3404_R1_00001`) son haline getirildi.
    - `Zero-Leakage Battery ADC Sense` (`Q2/Q3` + `R11/R14/R69/R70`) devresindeki bağlantı hatası ve `+VSYS` neti düzeltildi.
    - Güç/şarj/USB Schottky diyotları **`PMEG4020ER_115` (`40 V / 2 A`)** (`D1, D2, D3, D4, D10`) ile güncellendi.
  - **Task 5.3 — Yeni `RGB.SchDoc` Sayfası ve `+5 V` LDO İptali:**
    - 3× **`WS2812B2020`** (`D7–D9`) ayrı şematik sayfasına taşınıp doğrudan **`+3V3`** ile beslendi (`STM32_PB1` sürüşü). V2.01'deki `+5 V` `XTP2201` LDO kaldırılarak hem BOM maliyeti hem uyku akımı hem de lojik seviye riski elimine edildi.
  - **Task 5.4 — 868 MHz Ayrık RF Tasarımı (`CMT2300A-EQR`):**
    - Hazır `RFM300W-433S2` modülü yerine ayrık **`CMT2300A-EQR` + `26.000 MHz` kristal + L/C matching ağı + `PCB_ANT`** içeren 868 MHz RF katı (`RF_868_*` netleri) ve `AP22814AW5-7` güç anahtarlaması tamamlandı.
  - **Task 5.5 — `Voice`, `Touch`, `Gyro`, `BLE` ve `FingerPrint` Düzeltmeleri:**
    - `Voice.SchDoc`: `PAM8302AASCR` Pin 7 (`GND`) bağlantısı düzeltildi, `AP23341 SBT` (`Sound_finished`) → `PAM8302 SD` kontrolü ve tetikleme modları notu eklendi.
    - `Touch.SchDoc`: `TS06` `EP` (Pin 17) `GND`'ye bağlandı, `HL1–HL3` dokunmatik pad'leri ve `Donanım → Yazılım Notu` şemaya işlendi.
    - `Gyro.SchDoc`: `LIS3DHTR` `GYRO_INT1/INT2` (`PB4/PB5`), `CS`/`SDO → +3V3` (`0x19`), `RES → GND` ve `4.7 K` I2C bağlantıları tamamlandı.
    - `BLE_Module.SchDoc`: `ESP32-C6-MINI-1-N4` + `AP22814AW5-7` (`U16`) + `Q7/Q8` otomatik DTR/RTS + `J6` (`2355172-6`) 6-pin debug/programlama portu eklendi.
    - `MAIN.SchDoc`: Parmak izi konnektörü `J4` (`BM06B-SRSS-TB(LF)(SN)`) numaralandırılıp `AP22814AW5-7` (`U13`, `STM32_PB14`) yük anahtarına bağlandı.
    - Mekanik buton seçimi için `GPTS203212B` kütüphanesi ve 3D STEP modeli eklendi.

---

### Faz 6 — Çoklu PC Senkronizasyonu ve Remote Çalışma Ortamı Kurulumu (Aralık 2026)
- **State:** `Done` *(GitHub / Remote senkron birleştirme kontrolü önerilir)*
- **Tamamlanan Task'lar:**
  - **Task 6.1 — Remote Proje Kurulumu ve Çoklu PC Senkronizasyonu:** İki farklı bilgisayar arasında donanım dosyalarının (şematik, kütüphane, PCB ve dokümantasyon) versiyon çakışması olmadan senkron yürütülmesi için proje **Remote ortamda** açılarak merkezi erişim ve çalışma düzeni kuruldu.
  - **Task 6.2 — Versiyon Kontrol & Arşivleme (`lock_iot_projects`):** V2.01, V3.0 KiCad referans şemaları ve V3.0 Altium dosyaları Git deposu (`https://github.com/buraky36/lock_iot_projects.git`) altına alındı.

---

## Açık Kalan Kontroller / Sıradaki Backlog Task'ları (`To Do`)

12 Aralık tarihli son şematik PDF çıktısında ve yerel Git durumunda tespit edilen, PCB üretimi öncesinde kapanması önerilen kontrol maddeleri:

- [ ] **GitHub / Remote Senkron Birleştirme:** Yerel `main` dalı ile `origin/main` arasındaki 3/1 commit ayrışmasının birleştirilmesi ve Remote'taki son 12 Aralık Altium dosyalarının (ve `RGB.SchDoc`'un) depoya senkron edilmesi.
- [ ] **`Touch.SchDoc` (`TS06`) Kanal Kontrolü:** Şema üzerindeki yazılım notunda `CS1 (ID_SEL)` `GND` ve aktif butonlar `CS2–CS4` yazıyor; ancak 12 Aralık çiziminde `KEY1` (`HL1`) `CS1`'e, `KEY2/3` `CS2/CS3`'e bağlanmış görünüyor (`CS1` I2C adres pini olduğu için üretim öncesi kesin teyit edilmeli).
- [ ] **`Voice.SchDoc` (`VOICE_AMP_SHUTDOWN`):** Port `MAIN.SchDoc`'ta `STM32_PB12`'ye bağlı ancak `Voice.SchDoc` içinde serbest duruyor (`PAM8302 SD` şu an sadece `AP23341 SBT / Sound_finished` hattından sürülüyor; bilinçli tercihle bırakılacaksa port temizlenmeli).
- [ ] **`MCU.SchDoc` `32.768 kHz` Yük Kapasiteleri (`C10/C11`) & `Power.SchDoc` `R21` Kılıf Gücü:** Kristalin `C_L` yük kapasitesi değerine göre `10 pF` uygunluğunun teyit edilmesi ve `R21 (100 R)` balance direnci kılıfının en az `0805`/`1206` olduğunun doğrulanması.
- [ ] **V3.0 PCB Yerleşimi, DRC, Simülasyon (TI WEBENCH / SPICE) ve Üretim Çıktıları (Gerber / BOM / CPL).**

---

## Veri Kaynakları ve Kapsam Notu

- **V2.01 Baseline & PCB Çıktıları:** `../Hardware/OK0110_Motorlu Ev Kapı Kilidi_V2_01/` (`schematic_final_2026-09-15/README_FINAL_SCHEMATIC_AND_PCB_PLAN.md`, `OK0110_V2_01_JLCPCB_Gerber.zip`, `production/`)
- **V3.0 KiCad Referans Şemaları & Altium Proje Yapısı:** `../Hardware/OK0110_Motorized_Door_Lock_V3.0/` (`KiCad_Ref/`, `1.PRJ/`, `2.SCH/`, `3.PCB/`, `4.LIB/`)
- **Son Altium V3.0 Şematik Çıktısı (12.12.2026):** `Schematic Prints(=VariantName).PDF` (10 sayfa)
- **Pin Atama Referansı:** `OK0110_STM32_Pin_Tablosu_SonHal.pdf`
- **Git Deposu:** `https://github.com/buraky36/lock_iot_projects.git` (`origin/main`)
