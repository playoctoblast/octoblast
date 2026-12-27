# Octoblast internet sunucusu: kurulum, kontrol, güncelleme

Bu klasör, "İnternetten Oyna" için gereken sunucuyu kurman, kontrol etmen ve güncellemen için. Komutlar kendi
bilgisayarında (macOS ya da Linux) **Terminal**'de, **bu klasörün içinden** çalışır. Kit kendi kendine yeter: sunucuda
Rust ya da derleme gerekmez, program `kit/BUILDINFO`'daki parmak iziyle denetlenir. Sunucu adresi hiçbir dosyaya
yazılmaz; adresi oyunculara sen verirsin.

```
cd <bu klasör>
```

Sunucu programı: kaynakta `net/blt2-net` içindeki `blt2-server`; kitte ve sunucuda adı `octoblast-server`
(`kit/octoblast-server.x86_64-linux-musl`, sunucuda `/opt/octoblast/current/octoblast-server`). Lobi (TCP) ve oyun ile
sesli sohbet (UDP) aynı portta. Kopan oyuncunun karakteri yerinde durur, tek
cihazdan parti ve sesli sohbet açık. Tuş gecikmesi tavanı 83 ms. Herkese açık sunucu sınırları (IP başına hız
sınırları, geçici yasak, bağlantı sınırı) programın varsayılanlarıyla çalışır. Olay kaydı `journalctl -u octoblast-server`
içinde.

**Lobi anahtarı:** Kit, sunucunun lobi anahtarını ilk kurulumda sunucunun üzerinde bir kez yapar
(`/opt/octoblast/lobby.key`, yalnız servis kullanıcısı okuyabilir) ve sonraki her `kur.sh` / `guncelle.sh`'de korur.
Oyun bir sunucunun anahtarını hatırlar; anahtar aynı kaldıkça yeniden başlatma ve güncellemeden sonra da sunucuya güvenir.
Bu dosyayı silme, kopyalama ya da başka sunucuya taşıma. Silinirse kit yenisini yapar ve oyuncular sunucu adresini bir kez
yeniden kaydetmelidir.

**Port:** Kitin varsayılan portu `kit/BUILDINFO`'daki `default_port` satırında yazar (TEST paketleri 26790, genel
paketler 26700). Oyuncular yalnızca IP yazarsa oyun bu portu kullanır; başka bir port seçersen `IP:port` vermelisin.

## Gerekenler

- Ubuntu LTS (x64) çalışan bir sunucu (en küçük plan yeter: 1 çekirdek, 1 GB bellek).
- Sunucuya `root` olarak SSH anahtarıyla girebilmek. Kit şu anahtarı kullanır: `OCTOBLAST_SSH_KEY` ortam değişkeni,
  yoksa `~/.ssh/id_ed25519_octoblast`, o da yoksa `~/.ssh/id_ed25519`. Yeni anahtar için:

  ```
  ssh-keygen -t ed25519 -f ~/.ssh/id_ed25519_octoblast
  ```

  Açık yarısını (`~/.ssh/id_ed25519_octoblast.pub`) sunucuyu açarken sağlayıcının panelinde **SSH Key** olarak seç.
  Şifreyle girişi kullanma.

## Sıfırdan yeni sunucu (~10 dakika)

1. Sağlayıcının panelinde Ubuntu en yeni **LTS** (x64) ile bir sunucu aç, SSH anahtarını seç.
2. Sunucunun **IPv4** adresini kopyala ve:

   ```
   ./kur.sh <IPv4 adresi>
   ```

   Güvenlik ayarları (yalnız anahtarla giriş, güvenlik duvarı, otomatik güvenlik güncellemeleri), sunucu programı ve
   kontroller. Son satır: `Oyunculara vereceğin sunucu adresi: ...`. Tekrar çalıştırılabilir; bozulanı onarır.
   İlk bağlantıda sunucunun **SSH parmak izi** yazdırılır (`SHA256:...`): sağlayıcının web konsolundaki parmak iziyle
   karşılaştır; farklıysa dur. İstersen komuttan önce `OCTOBLAST_HOST_FINGERPRINT=SHA256:...` ver, kit kendisi karşılaştırır.
   Sonraki komutlar (`guncelle.sh`, `durum.sh`) yalnız bu kayıtlı anahtarı kabul eder.
3. Adresi oyunculara sen ver: oyunda **İnternetten Oyna** › **Sunucu adresi** › **Kaydet** (bir kez).

Sunucuda o portu başka bir program kullanıyorsa (ör. aynı makinedeki başka bir oyun sunucusu) kit ona dokunmaz ve
durur; `--port` ile başka bir port seç.

## Kontrol: sunucu çalışıyor mu?

```
./durum.sh <sunucu IPv4 adresi>
```

Servisin durumu, sürüm, şu an kaç oda ve oyuncu olduğu, bekleyen güvenlik güncellemeleri ve sunucunun bu kitin
programını çalıştırıp çalıştırmadığı. Sunucuda hiçbir şeyi değiştirmez. **"YENİDEN BAŞLATMA bekliyor"** yazarsa, kimse
oynamıyorken:

```
ssh -i <anahtar> root@<sunucu IPv4 adresi> systemctl reboot
```

## Güncelleme (yeni oyun sürümü)

Oyuncuların oyunu ile sunucu aynı sürümden olmalı. Yeni sürümün kitiyle, kimse oynamıyorken (süren maçlar biter):

```
./guncelle.sh <sunucu IPv4 adresi>
```

Önceki program sunucuda `/opt/octoblast/previous` olarak kalır.

## Adres yabancıların eline geçtiyse

- **Port değiştir:** `./kur.sh <IPv4 adresi> --port 27311` (1024–65535). Son satırdaki yeni `IP:port`'u yalnızca
  oyuncularına ver.
- **Yeni sunucu:** yukarıdaki adımlar, yeni adres.

Eski sunucuyu silmek senin adımın (sağlayıcının panelinde). Sonra kendi bilgisayarında:
`ssh-keygen -R <eski IPv4 adresi>`.
