# OBS-Lite v2.3

**OBS-Lite**, Windows 10/11 (x64) için harici program, codec paketi veya sürücü gerektirmeden çalışan, **`1800 KB` (`1.758 MB`) tek taşınabilir `.exe`** (`1246.5 KB` / `1.217 MB` LZMS kurulum sihirbazı) boyutunda, arka planda konsol penceresi açmayan (**zero CMD**), donanım hızlandırmalı sıfır-kopya **4K60 ekran kaydedici**, **Raw Input Canlı Makro Kısayolları**, **Stüdyo Ses DSP (Broadcast Kalitesi)**, **Görüntü/Kamera (PiP) Katmanları** ve **Doğrudan Sanal Kamera (`OBS-Lite Virtual Camera`)** uygulamasıdır.

![OBS-Lite Ana Arayüz (Koyu Tema)](screenshots/main_ui_dark.png)

## Neler Yeni? (v2.3)

- **Raw Input (`RIDEV_INPUTSINK`) Küresel Kısayollar & Kullanıcıya Özel Sesli Bildirimler:** Windows `RegisterHotKey` kısıtlarını aşarak `F12`, `Shift+F12`, `PrintScreen` / `Ctrl+PrintScreen` gibi tuşları her pencereden kararlı algılar. Özel WASAPI Render ses motoru yalnızca kullanıcıya net onay sesleri verirken, Windows Process Loopback (`Uygulama Harici Masaüstü`) ve `PrivateCueSuppressor` çentik/kapı filtresi MP4 kaydını bip seslerinden tamamen temiz tutar.
- **Kilitlenmeyen Anında Kayıt Durdurma:** `FinalizeRecordingWorker` MP4 kapatma ve kayıpsız kırpma işlemlerini arka planda yürütür; durdur butonuna bastığınız anda arayüz serbest kalır (`Kaydediliyor...`).
- **Gerçek 4K Netliği & Seçilebilir Önizleme Kalitesi:** `PeakConstrainedVBR` + açık `MeanBitRate` (`45 Mbps` 4K30 / `65 Mbps` 4K60 / `20 Mbps` 1080p60) + `QualityVsSpeed=80` + DX11 Edge Enhancement; `Görünüm`, önizleme sağ tık ve `Ayarlar -> Video` üzerinden `360p / 720p / 1080p / Ultra (4K)` seçilebilir Önizleme Kalitesi.
- **Sıfır Buton Titremesi & Yavaş Akıcı Kaydırma:** `D3D11Context::LockContext()` ile UI çizimi/yakalama/ölçekleme GPU eşzamanlılığı + `Present(0,0)` ve `0.38x` yumuşatılmış fare tekerleği kaydırma.
- **OBS Tarzı Görüntü ve Kamera (PiP) Katmanları (`SceneOverlayManager`):** Görünmez katmanda sıfır ek yük, WIC ile PNG/JPG fotoğraf desteği, açıkken çalışan Media Foundation webcam yakalama, önizleme tuvalinde seçim çerçevesi + sürükleme + köşeden oranlı boyutlandırma, `Kaynaklar` panelinde `+ / - / ⚙` araç çubuğu.
- **Canlı Kayıt Tuş Kombinasyonları (Başlangıçta Kapalı — İsteğe Bağlı):** İlk açılışta **Karşılama Ekranı**nda tanıtılır ve güvenlik için başlangıçta kapalı (`liveMacrosEnabled = false`) gelir; **`Ayarlar -> Kısayollar`** üzerinden tek tıkla açılıp özelleştirilebilir (`F12` 2x, `Shift+F12` 4x, `F11` son 5 sn kırp, `Shift+F11` son 10 sn kırp, `Ctrl+F11` PNG ekran görüntüsü, `F7` işaret `_isaretler.txt`, `Ctrl+F9` böl, `Ctrl+F8` Stüdyo Ses, `Ctrl+Shift+B` Gizlilik Siyah Ekranı).
- **Sıfır Titremeli Fare İmleci + Stüdyo Ses + Sanal Kamera:** DXGI Pointer Sync + QPC ızgara, `+6.0 dB` (`0..+24 dB`) kazanç + Broadcast DSP, dahili `1280x720 @ 30 FPS` DirectShow Sanal Kamera (`OBS-Lite Virtual Camera`).

---

## Ekran Görüntüleri

| Koyu Tema (OBS Yami) | Açık Tema (Beyaz) |
| :---: | :---: |
| ![Koyu Tema](screenshots/main_ui_dark.png) | ![Açık Tema](screenshots/main_ui_light.png) |

| Karşılama & Makro Tanıtımı | Kısayollar ve Canlı Makrolar |
| :---: | :---: |
| ![Karşılama Ekranı](screenshots/welcome_screen.png) | ![Kısayollar](screenshots/settings_hotkeys.png) |

| Stüdyo Ses (DSP + Boost) | 4K UHD & Önizleme Kalitesi |
| :---: | :---: |
| ![Stüdyo Ses Ayarları](screenshots/settings_studio_audio.png) | ![Video 4K Ayarları](screenshots/settings_video_4k.png) |

| Sanal Kamera Ayarları | Canlı İstatistik Penceresi |
| :---: | :---: |
| ![Sanal Kamera](screenshots/settings_virtual_devices.png) | ![İstatistikler](screenshots/stats_window.png) |

| LZMS Kurulum Sihirbazı (`1246.5 KB`) |
| :---: |
| ![Kurulum Sihirbazı](screenshots/installer_wizard.png) |

---

## Öne Çıkan Teknik Özellikler

- **Sıfır Kopya GPU Hattı:** DXGI Desktop Duplication / Windows.Graphics.Capture -> `SceneOverlayManager` katman birleştirme -> D3D11 Video Processor (`NV12` + Edge Enhancement) -> **NVIDIA NVENC / AMD AMF / Intel QuickSync H.264 & HEVC** (`PeakConstrainedVBR`, donanım yoksa otomatik yazılım yedekleme).
- **Parçalı Doğrusal Zaman Çizelgesi & Kayıpsız MP4 Kırpma (`mp4_splicer`):** Canlı `2x`/`4x` hız geçişleri A/V senkronunu bozmaz; `F11` kırpma noktaları `CODECAPI_AVEncVideoForceKeyFrame` + `MFSampleExtension_CleanPoint` ile hizalanır ve kayıt sonunda yeniden kodlama olmadan arka planda birleştirilir.
- **Kare ve Dosya Güvenliği:** `#`, `%` ve Türkçe (`ŞĞİÜÖÇ`) içeren yollarda otomatik `IMFByteStream` (`SHCreateStreamOnFileEx`) yedekleme mekanizması.
- **Hafif ve Kurulabilir:**
  - `OBS-Lite.exe`: `1800 KB` (`1.758 MB`, dahili Sanal Kamera DLL dahil)
  - `OBS-Lite-Setup.exe`: `1246.5 KB` (`1.217 MB`, LZMS sıkıştırmalı kurulum + `Uninstall.exe` = `195.5 KB`)
  - Boşta `%0` CPU bekleme modu (simge durumundayken ve Sanal Kamera kapalıyken).

---

## Kurulum ve Kullanım

1. **`OBS-Lite-Setup.exe`** dosyasını indirin ve çalıştırın (kurulum klasörünü seçebilir, Masaüstü / Başlat Menüsü kısayolu oluşturabilirsiniz; yönetici izni gerekmez) veya doğrudan taşınabilir **`OBS-Lite.exe`** dosyasını çalıştırın.
2. İlk açılışta **Karşılama Ekranı** üzerinden temayı (**Koyu OBS Yami** veya **Açık Beyaz**), donanımınıza uygun profili (**Hafif / Laptop**, **Full HD Akıcı**, **Harici GPU 4K**), **Stüdyo Ses Modu**nu ve isteğe bağlı **Canlı Kayıt Makro Kısayolları**nı seçin.
3. Kısayollar sekmesinden (`Ayarlar -> Kısayollar`) tüm tuş kombinasyonlarını istediğiniz gibi değiştirebilirsiniz.

---

## Kaynak Koddan Derleme

### Gereksinimler
- Windows 10/11 (x64)
- **Visual Studio 2022** (*C++ ile masaüstü geliştirme* iş yükü + Windows 10/11 SDK)
- PowerShell 5.1+

### Derleme Komutu

```powershell
# Sadece taşınabilir OBS-Lite.exe ve OBS-Lite-VCam.dll derlemek için:
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "build.ps1"

# DLL + OBS-Lite.exe + Uninstall.exe + LZMS OBS-Lite-Setup.exe paketi oluşturmak için:
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "installer\build_installer.ps1"
```

Derlenen dosyalar `build\` klasörüne yazılır:
- `build\OBS-Lite.exe`
- `build\OBS-Lite-VCam.dll`
- `build\Uninstall.exe`
- `build\OBS-Lite-Setup.exe`

---

## Lisans

Bu proje [MIT Lisansı](LICENSE) altında açık kaynaklı olarak sunulmaktadır.
