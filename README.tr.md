# QWFG

**1.1.0 Alpha 4.1 · Stability** &nbsp; / &nbsp; Windows x64 &nbsp; / &nbsp; [English](README.md)

QWFG, SDR oyun penceresini yakalar ve Vulkan ile iki gerçek kare arasına ara kareler üretir. Gerçek karelere öncelik verir. GPU yoğunsa ara kare üretimini atlayabilir.

**[Windows x64 için indir ↗](https://github.com/biciciarda0-lgtm/fg-overlay/releases/download/qwfg-v1.1.0-alpha4.1/QWFG-1.1.0-Alpha4.1-win-x64.zip)** · [SHA-256](https://github.com/biciciarda0-lgtm/fg-overlay/releases/download/qwfg-v1.1.0-alpha4.1/QWFG-1.1.0-Alpha4.1-win-x64.zip.sha256) · [Sürüm notları](https://github.com/biciciarda0-lgtm/fg-overlay/releases/tag/qwfg-v1.1.0-alpha4.1) · [Kaynak kodu](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg)

## Hızlı başlangıç

1. ZIP’in tamamını yazma iznin olan bir klasöre çıkar. Oyunu SDR pencere modunda aç, ardından şu dosyayı çalıştır `QWFG.exe`.
2. Oyun penceresini seç. İlk deneme için şu ayarları kullan **Stability / Alpha 4.1**, **Paced WGC**, **Adaptive FG**.
3. Aşağıdan bir profil seç. **Start capture** düğmesine bas ve oyuna dön.
4. **F10** ölçümleri gösterir. Çalışmazsa **Ctrl + Shift + F10** kullan. Yakalamayı **Ctrl + Shift + F11** ile durdur.

## Profil seçimi

Oyunun düzenli olarak koruyabildiği bir hız seç. **Oyun içi FPS sınırını elle aynı değere ayarla.** QWFG yalnızca kendi kabul ettiği kareleri sınırlar.

| Oyun içi sınır | QWFG | FG ile hedef |
| --- | --- | --- |
| 30 FPS | Stable 30 | 60 FPS |
| 45 FPS | Stable 45 | 90 FPS |
| 60 FPS | Stable 60 | 120 FPS |
| Değişken | Auto | Dinamik |

Bunlar hedef değerlerdir. Ekran yenileme hızı, yakalama zamanlaması ve GPU yükü sonucu etkiler. FG gecikme ekler. **Real**, QWFG’nin sunduğu kaynak kareleri sayar ve oyun sayacından farklı olabilir. Ekranda fiziksel olarak gösterilen kareler ölçülmez.

Profil önerisi için **Real diagnostic** modunu FG kapalı olarak çalıştır ve dört aktif saniye sonra F10’a bak. Aynı çalıştırılabilir dosyayı kullanan oyunlar ayarları paylaşır. Ayar dosyası `profiles41.ini`.

## Sürümler ve destek

- [Alpha 4.1](https://github.com/biciciarda0-lgtm/fg-overlay/releases/tag/qwfg-v1.1.0-alpha4.1) · Güncel deneysel sürüm · [Otomatik testler](https://github.com/biciciarda0-lgtm/fg-overlay/actions/runs/49854740421)
- [Alpha 2.9](https://github.com/biciciarda0-lgtm/fg-overlay/releases/tag/qwfg-v1.1.0-alpha2.9) · Önceki sürüm
- [Alpha 2.3 Prime](https://github.com/biciciarda0-lgtm/fg-overlay/releases/tag/qwfg-v1.1.0-alpha2.3) · Kare zamanlaması için referans

[Hata bildir](https://github.com/biciciarda0-lgtm/fg-overlay/issues/new/choose) · [Katkı rehberi](CONTRIBUTING.md) · [Mimari](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg/ARCHITECTURE.md) · [Testler](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg/TESTS.md)

## Katkıda bulunanlar ve teşekkürler

- **[@biciciarda0-lgtm](https://github.com/biciciarda0-lgtm)** — proje yönetimi, entegrasyon ve oyun testleri
- **ChatGPT (OpenAI)** — mimari, kodlama, inceleme ve testlerde yapay zekâ desteği
- **Gemini (Google)** — yama geliştirme ve zamanlama analizinde yapay zekâ desteği

QWFG, LarpFG ve ZeroFG çalışmalarından yararlanır. Lisans ve katkı bilgileri için [MIT](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg/LICENSE) · [Apache-2.0](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg/licenses/ZeroFG-Apache-2.0.txt) · [NOTICE](https://github.com/biciciarda0-lgtm/fg-overlay/tree/390d9c815050f352eeb0b74cbfa20b0f4d837c46/qwfg/NOTICE).
