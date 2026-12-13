# LarpFG Reborn

[English](#english) · [Türkçe](#türkçe)

## English

Experimental frame generation for Windows x64. LarpFG uses RIFE to generate a frame between two consecutive game frames and displays it over the game window.

[Download the Windows x64 alpha](https://github.com/biciciarda0-lgtm/fg-overlay/releases/tag/v0.6.0-alpha.1) · [Source code and technical details](https://github.com/biciciarda0-lgtm/fg-overlay/tree/larpfg-reborn/reborn)

### Getting started

1. Download the Windows ZIP from the release page and extract the entire archive into one folder.
2. Start your game in SDR and borderless windowed mode. For the first test, cap the game at 30 FPS.
3. Run `larpfg-reborn.exe`, select the game window, and click **FG X2 BASLAT** (start 2× frame generation).
4. Press **Ctrl+Shift+F11** to stop.

You need a Vulkan-capable graphics driver and the Windows C++ runtime. In this alpha, enabling frame generation can lower FPS or cause generated frames to pause briefly. Check `larpfg.log` when investigating performance issues.

## Türkçe

Windows için deneysel, RIFE tabanlı bir kare üretim uygulaması. İki oyun karesi arasına bir ara kare üretir ve seçilen pencerenin üzerinde gösterir.

[Windows x64 alfa sürümü](https://github.com/biciciarda0-lgtm/fg-overlay/releases/tag/v0.6.0-alpha.1) · [Kaynak kodu ve teknik ayrıntılar](https://github.com/biciciarda0-lgtm/fg-overlay/tree/larpfg-reborn/reborn)

### İlk çalıştırma

1. Sürüm sayfasından Windows ZIP’ini indirip tamamını bir klasöre çıkar.
2. Oyunu SDR ve kenarlıksız pencere modunda aç. İlk deneme için oyunun FPS sınırını 30’a ayarla.
3. `larpfg-reborn.exe` dosyasını aç, pencere listesinden oyunu seç ve **FG X2 BASLAT** düğmesine bas.
4. Durdurmak için **Ctrl+Shift+F11** kullan.

Vulkan destekli ekran kartı sürücüsü ve Windows C++ çalışma zamanı gerekir. Alfa sürümünde kare üretimi açıkken FPS düşebilir veya üretim kısa süreliğine durabilir. Performans sorunlarını incelerken uygulamanın yazdığı `larpfg.log` dosyasını kullanabilirsin.
