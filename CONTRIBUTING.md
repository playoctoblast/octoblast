# Contributing / Katkı

[Türkçe aşağıda](#türkçe)

**Problems and ideas:** open an issue and fill in the form.

**Code:** send a pull request. The maintainer looks at every one and decides; nothing goes in by itself. For anything
larger than a small fix, open an issue first, so that you do not work for nothing.

- Build and test as the [README](README.md) describes. For the server also run `cargo test --release` in `net/blt2-net`.
- One pull request, one change. Say what you tried and on which device; say what you did not try.
- Some files decide which builds may share a room (`build/identity_files.txt` lists them after configuring). Changing one,
  even a comment, gives the build another identity, and it can no longer join the rooms of the released version. Say so in
  the pull request.
- The server exists twice: in Rust (`net/blt2-net`) and in C++ inside the app (`app20/lansrv`). A change of the protocol
  belongs in both.
- Your contribution is published under the licence of the part you change: GPL-3.0-only for the app, AGPL-3.0-only for the
  server.

**Never send:** a game file (ROM) or parts of it, a BIOS or firmware dump, code or data taken from the game or from a
console maker's development kit, save files, keys, passwords, or names and addresses of other people.

A security problem: do not write the details into an issue. Use "Report a vulnerability" on the repository's Security
page if it is there; otherwise open an issue that only says that you found one.

## Türkçe

**Sorunlar ve öneriler:** bir kayıt (issue) aç ve formu doldur.

**Kod:** bir değişiklik önerisi (pull request) gönder. Her birine bakılır ve karar verilir; kendiliğinden bir şey girmez.
Küçük bir düzeltmeden büyük işlerde önce bir kayıt aç, boşuna çalışma.

- [README](README.tr.md)'de yazdığı gibi derle ve dene. Sunucu için `net/blt2-net` içinde `cargo test --release` de çalıştır.
- Bir öneri, bir değişiklik. Neyi, hangi cihazda denediğini yaz; denemediğini de yaz.
- Bazı dosyalar hangi derlemelerin aynı odaya girebileceğini belirler (yapılandırmadan sonra `build/identity_files.txt`
  listeler). Birini değiştirmek, yalnız bir yorum bile olsa, derlemeye başka bir kimlik verir; yayımlanan sürümün
  odalarına giremez. Bunu öneride yaz.
- Sunucu iki kez vardır: Rust (`net/blt2-net`) ve uygulamanın içinde C++ (`app20/lansrv`). Protokol değişikliği ikisine de
  girer.
- Katkın, değiştirdiğin parçanın lisansıyla yayımlanır: uygulama GPL-3.0-only, sunucu AGPL-3.0-only.

**Asla gönderme:** oyun dosyası (ROM) ya da parçası, BIOS ya da firmware dökümü, oyundan ya da bir konsol üreticisinin
geliştirme paketinden alınmış kod ya da veri, kayıt dosyası, anahtar, şifre, başkalarının adı ve adresi.

Güvenlik sorunu: ayrıntıyı kayda yazma. Deponun Security sayfasında "Report a vulnerability" varsa onu kullan; yoksa yalnız
bir sorun bulduğunu söyleyen bir kayıt aç.
