# QWFG 1.1.0 Alpha 5.1 inceleme raporu

İnceleme adayıdır. Windows derlemesi, gerçek GPU ve oyun doğrulaması bekleniyor. Sürüm yayımlanmadı.

## Kapsam ve kanıt

Alpha 5.0 tabanı `2e7c399b5460e88714e56ccd09d9ac26fa6d64fe`, Alpha 4.1 karşılaştırması `5095399754fb52a85c716df3d61b9316fe4ba760`. Aşağıdaki satırlar aksi belirtilmedikçe Alpha 5.0 içindeki qwfg dizinine aittir. İstekle birlikte yalnızca görev metni geldi. Sekiz oyun arşivine erişilemedi. 30, 60 ve sınırsız FPS için bildirilen 0,500/6,010, 0,283/12,086 ve 0,327/52,934 ms çiftleri kullanıcı gözlemidir. 3,95 ms bütçe ve F3 ile sunum arasındaki fark bağımsız ölçülmedi.

WGC havuzu → windows.inl içindeki toplu boşaltma ve Source::accept → CaptureBuffer → output.inl pump → SyncEngine::admit → Plan::take ve scheduleAlpha50 → Worker::start → Interop::launch → D3D11 anahtarlı kilit ve mülkiyet aktarımı → Bench::execute → QwVulkanEngine::preparePair ve synthesizePhase → Interop::finish → Worker::complete → SyncEngine::evaluate → Output::draw → recordDraw. Aynı anda tek GPU işi vardır. Üç sonuç dokusu üç paralel komut tamponu anlamına gelmez.

## Doğrulanmış bulgular

| Öncelik | Konum | Kanıt, sonuç ve düzeltme |
|---|---|---|
| P0 | pacing.h 521–523, 1030–1044, output.inl 510–514 ve 570 | Plan::result ilk ara kareden sonra afterMid değerini etkinleştiriyordu. Plan::pairMatches bu durumda çalışanı ve çizimi engelliyordu. Etkin takvimde A/B kimliği ve imleç doğrulanıyor. Sunumdan sonra beklemeye girmeden iş ve yakalama durumu tekrar okunuyor. Eski test doğrudan hazır sonuç vererek çalışan kontrolünü atlıyordu. |
| P0 | pacing.h 859–898, presentation_scheduler.h 45–92 | PLL kilidinden önce faz sayısı anlık ekran kapasitesiyle sınırlı değildi. İlk fazın daha kısa teslim penceresi bütçe kontrolünden sonra oluşuyordu. Tam ekran aralıkları ek fazları sınırlıyor. İlk iş sığmazsa daha düşük çarpanla eşit fazlar yeniden kuruluyor. Kesirli ilk hak FractionalBudget üzerinden korunuyor. |
| P0 | shaders/qw_motion_est.comp 17–69, qw_vulkan_backend.h 382–415 | Tek yarım çözünürlük seviyesinde r=4 ile 81 aday, iki yön, 3×3 SAD, iki görüntü kullanılıyordu. Piksel başına kaynak düzeyinde 2916 texture çağrısı vardı. Sürücü optimizasyonu ve önbellek nedeniyle bu fiziksel okuma sayısı değildir. Yeni 16×16 grup, 26×26 alanda iki görüntüden toplam 1352 texel yüklüyor. 10.816 bayt ortak bellek kullanıyor. Yarıçap ve iki yön korunuyor. Sınırda tam sayı koordinatları önceki doğrusal örneklemeyle farklı sonuç verebilir. Aritmetik maliyet ve doluluk ölçülmedi. |
| P0 | interop.inl 178–191, 413–466, main.cpp 785–817 | Compat önceden kuruluyordu ancak otomatik seçim yalnızca QW başlatma hatasını kapsıyordu. QW tam çözünürlükte çalışırken Balanced/Adaptive için azaltılmış yol sayaçları artabiliyordu. İki ardışık teslim süresi aşımından sonra tamamlanmış işin çıkışı bırakılıyor, maliyet geçmişi sıfırlanıyor ve Compat seçiliyor. 5 saniye ve 30 ardışık zamanında tamamlanma sonrasında yeni çiftte QW yeniden deneniyor. Bu eşikler mühendislik tercihidir. QW locked seçimi otomatik geçişi kapatır. |
| P1 | qw_vulkan_backend.h 423–450, 658–705, 719–757 | Kamera kapalıyken bile akış görüntüsü kopyalanıyordu. Artık SSBO sıfırlanıyor ve sentez doğrudan rafine akışı okuyor. Descriptor güncellemelerindeki geçici vektörler sabit dizilere taşındı. Kamera yeniden kullanıldığında yeni dispatch sayılmıyor. |
| P1 | main.cpp 172–178, 777–805, 834–854, windows.inl 314–321 ve 506–512, output.inl 268–278 ve 605 | Zaman damgaları hazırlık/örtülme ve sentez/yeniden yapılandırma/blit gruplarını kapsıyor. Saf shader çalışma süresi, kuyruk beklemesi ve fiziksel tarama bağımsız ölçülemiyor. Geçersiz örnekler eleniyor. Son planlanan oran ile başarılı Present oranı ayrıldı. Faz yaşı sunulan fazdan hesaplanıyor. |
| P1 | gpu_sync.h 116–141, interop.inl 310–346, output.inl 339–350 ve kapanış | Zaman aşımı sonrası yinelenen emeklilik çağrısı sahipliği temizleyebiliyordu. Durum ve sonuç doğrulanıyor. Zaman aşımı ve aygıt kaybında yeni giriş engelleniyor. Öncelik uygulama ve geri yükleme aynı kilitle sıralanıyor. |

Alpha 4.1, ReallyZero Compat kullanır. Alpha 5.0 ek olarak tam çözünürlükte özellik çıkarma, iki piramit geçişi, yarım çözünürlükte arama ve düzeltme, tam çözünürlükte örtülme, isteğe bağlı kamera indirgeme, sentez, yeniden yapılandırma ve blit çalıştırır. Aynı çözünürlükte kaynak FPS arttığında arama döngüsü büyümez. GPU rekabeti, zaman dilimi kesintileri ve sunum baskısı olası açıklamalardır. 52,934 ms değerinin dağılımı bilinmiyor. dynamic_budget.h içinde sınırlandırılan örnek artık hem hareketli ortalamaya hem yüzdelik hesabına giriyor.

## Sayaçların okunması

- capture_fps boşaltılan tüm karelerdir. valid_selected_fps odakta değerlendirilen geçerli adayları, accepted_fps kuyruğa verilenleri gösterir. Toplu boşaltma, birleştirme, süre aşımı, odak ve değiştirme kayıpları ayrı izlenir. windows.inl 650–730 ve 750–875 içindeki WGC aralığı, zaman damgası kontrolü ve kaynak sınırı ayrı aşamalardır. Oyun hızına zorunlu sınır eklenmedi.
- achieved_mult = (gerçek + üretilen başarılı sunumlar) / gerçek başarılı sunumlar. Payda sıfırsa NA. Kısa pencereler çift sınırlarını kesebilir. F3, yakalama, kabul, sunum ve ekran yenilemesi ayrı ölçümlerdir.
- qw_prepare, motion_reuse ve qw_synth tamamlanmış QW işlerini sayar. Sunumdan önce iptal edilen tamamlanmış işler dahil olabilir. pair_synth son QW çiftine aittir. İkinci faza izin verilmeyen 2× çalışmasında sıfır kullanım beklenir.
- GPU span komut aralığıdır. Submit ile tamamlanma arasından GPU aralığı çıkarılınca kalan süre saf kuyruk beklemesi değildir. F10 geniş görünümünde aralık dağılımı 8, 12, 17 ve 34 ms eşiklerini kullanır. Kamera için istek, dispatch ve gözlenemeyen etkinlik ayrıdır. Negatif süre göstergeleri ölçüm yok anlamındadır.

## Tekrarlanabilir doğrulama

Linux x86-64, GCC, CMake 3.31.6, glslangValidator ve spirv-val kullanıldı. Projedeki sabitlenmiş Vulkan başlıkları ve ZeroFG kullanıldı. Yeni çalışma zamanı bağımlılığı eklenmedi.

```sh
cmake -S qwfg -B build
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
for f in build/shaders/*.spv; do spirv-val --target-env vulkan1.3 "$f" || exit 1; done
cd build
# Adaptör 0 CPU Vulkan sürücüsü olduğunda
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation ./QWFG --benchmark --smoke --adapter 0 --software --qw-test
```

24/24 CTest başarılı. 10/10 shader derlendi ve SPIR-V doğrulandı. Mesa Lavapipe 25.0.7, LLVM 19.1.7 ile 320×192 testinde bir hazırlık, iki yeniden kullanım, üç sentez ve ardışık fazlarda farklı çıktılar doğrulandı. Eski çift reddi, geçersizleştirme, kamera aç/kapat, QW → Compat → QW ve resize geçti. Khronos doğrulama katmanında hata görülmedi. Bu çevrimdışı test WGC ve D3D11 kullanmaz.

alpha51_test.cpp, 144 Hz varsayımında 60 kaynak karesi, 650 µs iş ve 200 µs çizim ile aşağıdaki ara kare sayılarını üretti. İlk kare referans olarak ayrılır. Bunlar FPS ölçümü değildir.

| Kaynak FPS | 2× | 3× | 4× |
|---|---:|---:|---:|
| 30 | 59 | 118 | 177 |
| 60 | 59 | 59 | 59 |
| 90 | 35 | 35 | 35 |
| 100 | 25 | 25 | 25 |
| 120 | 11 | 11 | 11 |
| 144 | 0 | 0 | 0 |

alpha50_package_b_test.cpp artık her fazda gerçek çift kontrolünü çağırır. alpha51_test.cpp ayrıca yanlış epoch, zaman aşımı karantinası, odak sıfırlama, çarpan sınırı ve motor bekleme süresini sınar. Mevcut testler kayıt arşivi, kapanış, kaynak önceliği, sahne değişimi, çit ve saat hatalarını kapsar.

## Açık riskler ve oyun testi

Windows SDK, WinRT, D3D11 ortak dokuları, gerçek DXGI sunumu ve donanım GPU süreleri doğrulanmadı. Windows üzerinde x64 Release derlemesi, --ui-test, --warp-test ve donanımda --benchmark --smoke --qw-test çalıştırılmalı. Paket içinde shaders dizinindeki on SPIR-V dosyası bulunmalı. Eski 5.0 yayımlama iş akışları değiştirilmedi.

1. Aynı 144 Hz ekran, çözünürlük ve dünyada 4.1, 5.0, 5.1 otomatik ve QW locked ile aynı hareket rotasını üçer kez 60 saniye kaydedin. 30/60/90/100/120/144 ve sınırsız kaynak koşullarını, System/Paced WGC ve gerçek kare kontrolünü karşılaştırın.
2. 30 FPS için 2×, 3×, 4× faz sırası, çift başına hazırlık ve yeniden kullanım, sunum aralığı p95/p99, gerçek kare yaşı ve öncelik iptallerini inceleyin. Hassas yüzdelikler için olay izini kullanın. Hızlı kamera dönüşü, yazı, nişangâh, görüntü kenarı ve sahne kesmelerini videoyla değerlendirin.
3. 60 FPS ve üstünde GPU yükünü artırıp azaltın. Süre kaçırma, Compat geçişi, bekleme ve yeni çiftte dönüşü, odak kaybı, pencere boyutu değişikliği ve kapanışı sınayın. D3D11 ve Vulkan doğrulama katmanlarında sahiplik hatası arayın.
4. Kamera varsayılan kapalıdır. Kamera kapalıyken GPU sahne kesme işareti de sıfırlanır. Açıkken iki akış karıştırma aşamasının görsel etkisi ve gerçek düzeltme oranı doğrulanmadı. GPU geri okuması eklenmedi. Aynı çiftin sonraki fazlarında giriş dokuları yeniden aktarılabilir. Bu maliyet ve kısa faz pencerelerinde gerçek kare önceliği üretimi azaltabilir.

Beklenti, uygun aralıklarda birden fazla fazın çalışması ve gereksiz örnekleme ile pasif kamera maliyetinin azalmasıdır. 60 FPS üstünde toparlanma, 144 FPS sunum, F3 hızının korunması veya algısal kalite kazanımı kanıtlanmadı.
