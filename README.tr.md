# Octoblast

Octoblast, yalnızca Bomberman Land Touch! 2 için özelleştirilmiş, melonDS tabanlı bir emulatördür. 8 kişiye kadar
LAN'da ya da internet üzerinden oynanır. İçinde oyun dosyası ve BIOS yoktur.

[English](README.md)

**İndirme:** her platformun paketi ve kurulum notu [Releases sayfasında](https://github.com/playoctoblast/octoblast/releases).

Octoblast resmi olmayan bir hayran projesidir. Nintendo, Konami ya da başka bir hak sahibiyle bağı yoktur; onlar
tarafından onaylanmamış ya da desteklenmemiştir. Bütün markalar sahiplerine aittir.

## Ekran görüntüleri

Uygulamanın kendi ekranları (İngilizce arayüz, uydurma oyuncu adları). Oyun görüntüsü yoktur: maç ekranlarında oyun
alanı boş bırakıldı.

| | |
|---|---|
| ![Ana ekran](docs/screenshots/home.png)<br>Ana ekran: Parti Modu, LAN ya da internet | ![İnternetten Oyna](docs/screenshots/online.png)<br>İnternetten Oyna: sunucudaki odalar |
| ![Dolu bir oda](docs/screenshots/room.png)<br>Dolu bir oda: 8 oyuncu, sesli ve yazılı sohbet | ![Oyun karnesi](docs/screenshots/report.png)<br>Maç sonunda oyun karnesi |
| ![Kim kimi patlattı?](docs/screenshots/blast.png)<br>Kim kimi patlattı? | ![Ayarlar](docs/screenshots/settings.png)<br>Ayarlar: görüntü filtreleri, ses, kontroller |
| ![Maç özeti](docs/screenshots/summary.png)<br>Maç özeti: en iyi anlardan video, istersen spikerli | ![Liderlik tablosu](docs/screenshots/leaders.png)<br>İnternet sunucusunun liderlik tablosu |

## 3.7'de yeni

- **Oyundan video:** bir anı kısa klip olarak paylaş ya da uygulama en iyi anlardan bir "Maç özeti" yapsın (macOS,
  Windows, Android, iPhone ve iPad).
- **Maç spikeri:** bu videolarda her sahneye bir şaka; Claude yazar. Bak: [Maç spikeri](#maç-spikeri).
- **Liderlik tablosu:** internet sunucusunda; sen katılana kadar kapalı. Sunucu listesi ve şifreli sunucu.
- **LAN odası internetten izlenebilir**, LAN oyunu tekrar olarak sunucuya gönderilebilir.
- **iPhone ve iPad** (deneysel). İnternet odası artık Android'de de kurulur.
- **Görüntü filtreleri** PS4'ün grafik biriminde; her platformda oyun içi menüde de var.
- **Düzeltmeler:** oyuna dönme, oyun başlarken dışarıda kalan oyuncular, daha düzgün görüntü ve ses; benzetilen konsolda
  28 güvenlik açığı kapatıldı.

Herkesin güncellemesi gerekir: 3.6 ile 3.7 aynı odada oynayamaz.

## Ne yapar

- **8 kişiye kadar odalar:** aynı Wi-Fi'da (bir cihaz odayı kurar, diğerleri katılır) ve internet sunucusunda (lobi,
  oda listesi, kodlu özel oda, sohbet, atma ve yasaklama, odayı devretme, host göçü).
- **Kendi ağ katmanı**, DS yerel kablosuz bağlantısının yerine: her oyuncu için kare başına bir paket; tuş gecikmesi
  her odada ağa göre kendiliğinden seçilir (iyi ağda 33 ms, kötü ağda daha fazla; oda kuran 33–150 ms arası tavan
  seçebilir); geç doldurma; kopan oyuncu yerinde durur, oyun diğerleri için sürer.
- **Oyuna dönme, bilgisayar oyuncusunun yerine geçme, süren oyunu izleme** (internetten LAN odasını izlemek dahil).
- **Tekrarlar:** her oyun cihazda ve sunucuda saklanır; öne çıkan anlar; kısa klip ve özet videosu.
- **Liderlik tablosu:** internet sunucusunda, yalnız katılan oyuncular için.
- **Şifreli sesli sohbet** (bas-konuş ya da hep açık, aynı anda 7 konuşan, yankı engelleme, gürültü azaltma).
- **Görüntü filtreleri** (xBRZ, HQx, CRT) grafik kartında; telefon ve tablette dokunmatik tuşlar; tek cihazda 8 yerel
  oyuncuya kadar kumanda (Parti Modu).
- **Şifreli lobi ve oyun trafiği;** uygulamalar bilinen sunucuların açık anahtarını sabitler, yeni bir sunucuya ilk
  bağlanışta güvenir.
- **Herkese açık sunucu:** `46.101.235.227`. Projenin çalıştırdığı sunucu varsayılan portu kullanır; "İnternetten Oyna"
  ekranına yalnız bu IP'yi yazman yeter. Adresi değişebilir ya da sunucu kapanabilir. İsteyen kendi sunucusunu da
  çalıştırabilir: [Kendi sunucunu çalıştırmak](#kendi-sunucunu-çalıştırmak).

## Desteklenen oyun

Octoblast şimdilik tek bir oyunu destekler: **Bomberman Land Touch! 2**, Avrupa sürümü (oyun kodu YB2P). Oyun
dosyasının (ROM) kendi kopyan gerekir; sahip olduğun kartuştan çıkarılmış olmalı; biz vermeyiz. Uygulama ilk açılışta ("Kurulum"
ekranı) dosyayı SHA-1 ile denetler, başka bir dosyayı nedenini söyleyerek geri çevirir.

## Neler yok, neden

- **Oyun dosyası (ROM) yok.** Telif hakkı sahiplerine ait. Kendi kopyanı getir.
- **BIOS ya da firmware dökümü yok.** Gerekmez: uygulama melonDS'in içindeki açık kaynaklı FreeBIOS ile açılır,
  firmware'i kendisi üretir; her cihazda aynıdır (böylece odadaki her cihaz aynı makineyi çalıştırır).

## Platformlar

| Platform | Paket | Not |
|---|---|---|
| macOS 11 ya da yenisi (Apple Silicon ve Intel) | zip içinde `Octoblast.app` | Apple onayı yok: ilk açılışta "Yine de Aç" |
| Windows 10 / 11 (x64) | `blt2.exe` içeren zip | 3.7 şimdilik yalnız sanal makinede denendi, gerçek bir PC'de değil |
| Android 8 ya da yenisi (arm64) | APK | |
| iPhone / iPad, iOS 16 ya da yenisi | imzasız `.ipa` | **deneysel**: kendi Apple hesabınla imzalarsın; ücretsiz hesapla 7 gün çalışır, sonra yeniden imzalanır |
| Nintendo Switch | homebrew `.nro` | homebrew çalıştıran konsol gerekir; video yok |
| PlayStation 4 | homebrew `.pkg` | homebrew çalıştıran konsol gerekir; video yok |

## Maç spikeri

"Maç özeti" ve "Video oluştur" videolarında bir spiker olabilir: her sahnede Türkçe ya da İngilizce tek bir kısa şaka
söyleyen küçük bir bomba. Şakaları Anthropic şirketinin modeli Claude yazar. Bunun için bir Claude anahtarı gerekir:

- **sunucunun anahtarı:** internet sunucusunu çalıştıran kişi girer; oyuncuların bir şey yapması gerekmez. Bir oyun bir
  kez yazılır, herkes aynı satırları görür;
- **ya da kendi anahtarın:** Ayarlar > "Spiker". Yalnız sunucu yazamadığında kullanılır. Ücretini kendi Claude hesabın
  öder: video yaparken oyun başına bir istek. Anahtar sisteminin güvenli deposunda durur, bizim sunucumuza gönderilmez.

**Anthropic'e ne gider:** oyuncu adları ve oyundaki olaylar (kim, ne yaptı, hangi turda). Ses, sohbet, görüntü ve adres
gitmez. Anthropic bu modelin isteklerini 30 gün saklar. Anahtar yoksa ya da video penceresindeki "Spiker" kapalıysa hiçbir
şey gönderilmez, video şakasız yapılır. Videoyu yapan kişi, videoda adı geçen herkes için karar vermiş olur.

## Gizlilik

- **İnternet sunucusunda** sunucuyu çalıştıran kişi, her sunucuda olduğu gibi, oyuncu adını ve ağ adresini görebilir.
  Sunucunun olay dosyasına oyuncu adları ve bağlantı olayları yazılır; adres, sohbet ve oda adı yazılmaz.
- **Herkese açık sunucu, üzerinde oynanan oyunları tekrar olarak saklar:** oyuncu adları, basılan tuşlar ve ne zaman
  konuşulduğu; ne konuşulduğu değil. Bunları herkes "Tekrarlar" > "Sunucu"da izleyebilir. 90 gün sonra, yer dolarsa daha
  önce silinirler. Özel odalar için de böyledir.
- **Sesli sohbet** sunucudan geçer, yolda şifrelidir; sunucu sesi iletir, saklamaz.
- **Liderlik tablosu** adını, cihazını (telefonda modelini de) ve sayılarını yalnız "İstatistiklere gir" açıkken yazar
  (başta kapalıdır). Kapatınca satırların gizlenir; "İstatistiklerimi sıfırla" onları siler.
- **"Sunucuya gönder"** (Ayarlar > Gelişmiş > "Günlüğü göster") uygulamanın günlüğünü sunucunun sahibine yollar. Uygulama
  önce ev klasörü yollarını, hesap ve cihaz adlarını, ağ adreslerini, MAC adreslerini ve anahtarları siler. Oyuncu adın ve
  sohbete yazılan adlar içinde kalabilir.
- Uygulama yalnız yazdığın sunucuyla (kullanırsan bir sunucu listesiyle) ve kendi Claude anahtarın varsa Anthropic'le
  konuşur. Reklam ve izleme yoktur; uygulama kendiliğinden güncelleme indirmez.

## Sorun bildirmek

GitHub'da bir kayıt (issue) aç ve formu doldur. İşe yarayanlar: sürüm (Ayarlar > Gelişmiş > "Hakkında ve lisanslar"), cihaz, oda türü
(LAN, internet, Parti), ne yaptığın, ne gördüğün ve saat.

Uygulama hâlâ açılıyorsa Ayarlar > Gelişmiş > "Günlüğü göster" > "Sunucuya gönder"e bas ve çıkan **kodu** kayda yaz.
Günlük dosyasının kendisini ekleme: adlar ve adresler yalnız uygulama gönderirken silinir.

**Asla ekleme:** oyun dosyası (ROM), BIOS, kayıt dosyası, tekrar ya da başkalarının adının göründüğü oyun resimleri.

## Kaynaktan derleme (macOS, masaüstü uygulaması)

Gerekenler: Xcode komut satırı araçları, CMake 3.16 ya da yenisi, Ninja, SDL2 (sürümlerde 2.32.10; örneğin
`brew install cmake ninja sdl2`), Python 3 ve sunucu için Rust (stable, 1.88 ya da yenisi). melonDS çekirdeği bu
depoda değildir: 1. adım onu tek bir belirli commit'ten indirir ve bu deponun yamalarını uygular.

```sh
# 1. melonDS çekirdeği: 906e9eb commit'i + bu ağacın yama dizisi (wp2/patches)
tools/repo/fetch_core.sh                 # https://github.com/melonDS-emu/melonDS'i melonDS-2.0/ içine indirir

# 2. sunucu (LAN odaları ve sesli sohbet için uygulamanın içine de konur)
(cd net/blt2-net && cargo build --release --locked)

# 3. uygulama
cmake -S app20 -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBLT2_BUILD_APP=ON -DBLT2_SESSION_STUB=OFF \
  -DBLT2_V3_SETUP=ON -DBLT2_CHANNEL=live -DBLT2_ENGINE_POLICY=lockstep -DBLT2_RENDERER=soft \
  -DENABLE_JIT=ON -DBLT2_BUILD_UI_HOST=OFF \
  -DBLT2_VOICE_SERVER_BIN="$PWD/net/blt2-net/target/release/blt2-server"
cmake --build build -j8
./build/blt2                              # ilk açılış: Kurulum ekranında ROM'unu göster
```

`-DBLT2_CHANNEL=live` "Octoblast"ı derler (veri klasörü `Octoblast`, varsayılan port 26700); varsayılan `test`
"Octoblast TEST"i derler (kendi veri klasörü, varsayılan port 26790). `build/blt2 --print-identity` oda kimliğini
yazar: aynı kaynaktan derlenenler birbirinin odasına girer; benzetilen makineyi değiştiren bir derleme (oturum, ağ
katmanı, çekirdek) başka bir kimlik alır ve giremez.

Testler: `cmake ... -DBLT2_BUILD_TESTS=ON`, sonra `./build/app_tests` ve `ctest --test-dir build`. Sunucu testleri:
`cd net/blt2-net && cargo test --release`.

Sürümlerde kullanılan paketleme betikleri: `app20/tools/macos/` (macOS), `app20/tools/windows/` (Windows, MSYS2 /
MinGW-w64), `android/tools/` (Android, NDK ve Gradle), `switch20/` ve `app20/host/switch/` (Switch, devkitPro),
`ps4/` (PS4, OpenOrbis araç zinciri), `ios/app/` ve `ios/tools/make_ipa.sh` (iPhone ve iPad). Bakımcının makineleri için yazıldılar; başka yerde küçük
değişiklik isteyebilirler.

## Kendi sunucunu çalıştırmak

Sunucu, `net/blt2-net` içindeki `blt2-server` programıdır (Rust). Tek program lobiyi (TCP), oyun ve ses trafiğini (UDP)
aynı portta sunar (varsayılan 26700).

- **Hızlı başlangıç (her işletim sistemi):** lobi anahtarını bir kez yap, sonra sunucuyu çalıştır; portu TCP ve UDP
  için aç. `lobby.key` dosyasını kimseyle paylaşma ve hep aynısını kullan: uygulamalar sunucunun anahtarını hatırlar,
  yeni bir anahtar görürlerse sunucuyu reddederler. `blt2-server --help` bütün seçenekleri listeler.

  ```sh
  blt2-server --gen-lobby-key lobby.key
  blt2-server --mode dedicated --port 26700 --lobby-key lobby.key --party on --voice on
  ```
  Sen açana kadar kapalı olanlar: tekrarlar (`--replays on --replay-dir KLASÖR`), liderlik tablosu
  (`--stats on --stats-dir KLASÖR`), oyuncu günlükleri (`--logs on --log-dir KLASÖR`), bilgisayar oyuncusunun yerine geçme
  (`--takeover on`), bütün sunucuya şifre (`--server-password-file DOSYA`) ve birinin sunucu listesinde yer alma
  (`--list-on ADRES --list-name AD`). Tekrarları ya da günlükleri açarsan oyuncularına söyle.
- **Spiker (isteğe bağlı):** sunucunun yanında çalışan ikinci küçük program, `net/spiker/blt2_spiker.py` (Python 3.9 ya da
  yenisi, kurulacak bir şey yok). Claude anahtarı yalnız ondadır ve dolar olarak koyduğun sınırda durur. Her oyun
  Anthropic'te para tutar: önceki metinle 14 sahnelik bir deneme yaklaşık 8 sent tuttu; bugünkü ölçülmedi.

  ```sh
  mkdir -m 700 creds state
  openssl rand -hex 32 > creds/token          # iki programın ortak anahtarı
  (umask 077; cat > creds/anahtar)            # Claude anahtarını yapıştır, Enter'a, sonra Ctrl-D'ye bas
  echo '{"acik": true, "aylik_dolar": 20, "gunluk_dolar": 2}' > ayar.json    # açık; aylık ve günlük sınır (UTC)
  python3 net/spiker/blt2_spiker.py serve --listen 127.0.0.1:26702 --state-dir state --settings ayar.json --creds creds
  # sunucuyu da şunlarla başlat:
  #   --replays on --replay-dir replays --spiker 127.0.0.1:26702 --spiker-token creds/token
  ```
- **Linux sunucu (Ubuntu LTS, x64):** `tools/pkg/server-kit/` içindeki kit, sıfırdan bir sunucuyu SSH üzerinden kurar:
  sertleştirilmiş systemd birimi, güvenlik duvarı, otomatik güvenlik güncellemeleri (`kur.sh`; durum `durum.sh`;
  güncelleme `guncelle.sh`; rehberi `SUNUCU_KURULUM.md`). Kiti `tools/pkg/build_server_kit.sh` yapar.
  Sürümde kitin hazırı da var, [Releases sayfasında](https://github.com/playoctoblast/octoblast/releases):
  `octoblast-server-kit-3.7-linux-x86_64-DATE.tar.gz` (`DATE` yerinde bir tarih yazar).
  Kitte (ve sunucuda) aynı programın adı `octoblast-server`'dır. Kit lobi anahtarını sunucuda bir kez yapar
  (`/opt/octoblast/lobby.key`) ve güncellemelerde korur.
  Halka açık kitin bugünkü sınırları:
  - sertleştirilmiş birim (sandık ayarları) incelendi ve kendi denetiminden geçti, ama henüz gerçek bir makinede
    başlatılmadı; `/snap` ve `PrivateIPC` davranışı Ubuntu dışındaki dağıtımlarda denenmedi;
  - `durum.sh` birimin sandık ayarlarını göstermiyor; ayrı bir birim sandığı denetimi yok;
  - tekrarları, liderlik tablosunu, günlükleri ve spikeri kit açmaz: yukarıdaki seçenekleri birime sen eklersin;
  - kötüye kullanım koruması (adres başına hız sınırları, geçici yasak, bağlantı sınırı) programın varsayılanlarıyla
    açık.
- Kendi sunucun herkese açık sunucuyla aynı yoldan kullanılır: oyuncular "İnternetten Oyna" ekranında onun `IP`'sini
  (varsayılan port) ya da `IP:port` yazar. Yeni bir sunucuya ilk bağlanışta güvenilir; uygulama anahtarını hatırlar.

## Lisans

Copyright (C) 2026 Octoblast contributors.

- **Uygulama:** GNU Genel Kamu Lisansı, yalnız sürüm 3 (**GPL-3.0-only**). Metin: `LICENSE`.
- **Sunucu** (`net/blt2-net`, `blt2-server` programı): GNU Affero Genel Kamu Lisansı, yalnız sürüm 3
  (**AGPL-3.0-only**). Metin: `net/blt2-net/LICENSE`. Sunucunun değiştirilmiş bir sürümünü başkalarına ağ üzerinden
  sunarsan, o sürümün kaynak kodunu onlara da açman gerekir.
- **Üçüncü taraf kodlar** kendi lisanslarıyla gelir; tam metinleri `THIRD_PARTY_NOTICES.md` ve `LICENSES/` içinde.
  melonDS çekirdeği GPL-3.0-or-later (GPL-3.0-only bütünle uyumlu); xBRZ görüntü filtresi uyarlaması GPL-3.0; HQx
  görüntü filtresi uyarlaması LGPL-2.1-or-later.

## Katkı

Hata kayıtları ve değişiklik önerileri (pull request) memnuniyetle karşılanır; her öneriye girmeden önce bakılır. Bak:
[CONTRIBUTING.md](CONTRIBUTING.md). Lütfen asla ROM, BIOS ya da firmware
dökümü, kayıt dosyası, durum kaydı, başkalarının oyununun tekrarı ya da başka oyuncuların adlarını içeren günlük
eklemeyin.
