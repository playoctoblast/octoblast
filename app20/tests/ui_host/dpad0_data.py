"""[DPAD-0] data of the navigation-map report (kept as Python because the repo's .gitignore allowlist does not take .json here).

SCREENS: the screens of the map, each with its representative states (state file names of tests/ui_host/states, or base fixtures).
PROBLEMS: the problem list, written by hand from the findings of dpad0_analyze.py / dpad0_verify.py; O = probability, E = impact
(the Turkish O and E; the English reports call them P and I), 1 to 5 each. `screen_ids` link a problem to the screens above.
"""
import json

SCREENS = json.loads(r'''[
 {
  "id": "home",
  "title_tr": "Ana ekran",
  "title_en": "Home",
  "states": [
   {
    "state": "home",
    "tr": "Masaüstü",
    "en": "desktop"
   },
   {
    "state": "home_switch",
    "tr": "Switch",
    "en": "switch"
   },
   {
    "state": "home_bios_missing",
    "tr": "BIOS eksik uyarısı ile",
    "en": "BIOS missing notice"
   }
  ]
 },
 {
  "id": "settings",
  "title_tr": "Ayarlar",
  "title_en": "Settings",
  "states": [
   {
    "state": "settings",
    "tr": "Masaüstü",
    "en": "desktop"
   },
   {
    "state": "settings_switch",
    "tr": "Switch",
    "en": "switch"
   }
  ]
 },
 {
  "id": "advanced",
  "title_tr": "Gelişmiş (Ayarlar alt sayfası)",
  "title_en": "Advanced (Settings sub-page)",
  "states": [
   {
    "state": "advanced",
    "tr": "Gelişmiş",
    "en": "Advanced"
   },
   {
    "state": "advanced_manual",
    "tr": "El ile sunucu/IP",
    "en": "Manual"
   },
   {
    "state": "advanced_log",
    "tr": "Günlük",
    "en": "Log"
   },
   {
    "state": "advanced_about",
    "tr": "Hakkında",
    "en": "About"
   }
  ]
 },
 {
  "id": "controls",
  "title_tr": "Kontroller (Ayarlar alt sayfası)",
  "title_en": "Controls (Settings sub-page)",
  "states": [
   {
    "state": "controls",
    "tr": "Masaüstü",
    "en": "desktop"
   },
   {
    "state": "controls_switch",
    "tr": "Switch",
    "en": "switch"
   },
   {
    "state": "controls_listen",
    "tr": "Tuş dinleme",
    "en": "Listening"
   }
  ]
 },
 {
  "id": "voice",
  "title_tr": "Sesli sohbet (Ayarlar alt sayfası)",
  "title_en": "Voice chat (Settings sub-page)",
  "states": [
   {
    "state": "voice_board_v2",
    "tr": "Sesli sohbet",
    "en": "Voice board"
   }
  ]
 },
 {
  "id": "about",
  "title_tr": "Hakkında sayfası",
  "title_en": "About page",
  "states": [
   {
    "state": "about_octoblast",
    "tr": "Hakkında",
    "en": "About"
   }
  ]
 },
 {
  "id": "setup",
  "title_tr": "Kurulum",
  "title_en": "Setup",
  "states": [
   {
    "state": "setup_ready",
    "tr": "Hazır",
    "en": "Ready"
   },
   {
    "state": "setup_empty",
    "tr": "Boş",
    "en": "Empty"
   },
   {
    "state": "setup_switch_ready",
    "tr": "Switch hazır",
    "en": "Switch ready"
   }
  ]
 },
 {
  "id": "party",
  "title_tr": "Parti Modu",
  "title_en": "Party Mode",
  "states": [
   {
    "state": "party",
    "tr": "Masaüstü",
    "en": "desktop"
   },
   {
    "state": "party_8",
    "tr": "8 oyuncu",
    "en": "8 players"
   },
   {
    "state": "party_switch",
    "tr": "Switch",
    "en": "switch"
   },
   {
    "state": "party_online",
    "tr": "LAN / İnternet seçimi",
    "en": "LAN / Internet pick"
   },
   {
    "state": "party_online_switch",
    "tr": "LAN / İnternet seçimi (Switch)",
    "en": "LAN / Internet pick (Switch)"
   }
  ]
 },
 {
  "id": "lan",
  "title_tr": "LAN listesi",
  "title_en": "LAN list",
  "states": [
   {
    "state": "lan",
    "tr": "Masaüstü",
    "en": "desktop"
   },
   {
    "state": "lan_empty",
    "tr": "Boş liste",
    "en": "Empty"
   },
   {
    "state": "lan_switch",
    "tr": "Switch",
    "en": "switch"
   },
   {
    "state": "lan_switch_ldn",
    "tr": "Switch yerel kablosuz",
    "en": "Switch local wireless"
   },
   {
    "state": "lan_party",
    "tr": "Parti odası",
    "en": "Party"
   }
  ]
 },
 {
  "id": "internet",
  "title_tr": "İnternet listesi",
  "title_en": "Internet list",
  "states": [
   {
    "state": "internet",
    "tr": "Masaüstü",
    "en": "desktop"
   },
   {
    "state": "internet_empty",
    "tr": "Boş liste",
    "en": "Empty"
   },
   {
    "state": "internet_switch",
    "tr": "Switch",
    "en": "switch"
   },
   {
    "state": "internet_party",
    "tr": "Parti odası",
    "en": "Party"
   },
   {
    "state": "internet_first",
    "tr": "İlk açılış",
    "en": "First visit"
   }
  ]
 },
 {
  "id": "room",
  "title_tr": "Oda",
  "title_en": "Room",
  "states": [
   {
    "state": "room",
    "tr": "Kurucu / odadaki",
    "en": "Host"
   },
   {
    "state": "room_host_alone",
    "tr": "Kurucu tek başına",
    "en": "Host alone"
   },
   {
    "state": "room_joiner",
    "tr": "Katılan",
    "en": "Joiner"
   },
   {
    "state": "room_party",
    "tr": "Parti odası",
    "en": "Party room"
   },
   {
    "state": "room_local_add",
    "tr": "Yerel oyuncu ekleme",
    "en": "Local add"
   },
   {
    "state": "room_voice",
    "tr": "Sesli sohbet açık",
    "en": "Voice on"
   }
  ]
 },
 {
  "id": "tab",
  "title_tr": "Tab menüsü (maç içi)",
  "title_en": "Tab menu (in a match)",
  "states": [
   {
    "state": "match_menu",
    "tr": "Masaüstü",
    "en": "desktop"
   },
   {
    "state": "match_menu_switch",
    "tr": "Switch",
    "en": "switch"
   },
   {
    "state": "match_party_menu",
    "tr": "Parti maçı",
    "en": "Party match"
   },
   {
    "state": "match_menu_voice_page",
    "tr": "Ses sayfası",
    "en": "Voice page"
   },
   {
    "state": "match_menu_voice",
    "tr": "Ses satırları",
    "en": "Voice rows"
   },
   {
    "state": "match_menu_replay_keep",
    "tr": "Tekrar kaydı",
    "en": "Replay keep"
   }
  ]
 },
 {
  "id": "cards",
  "title_tr": "Kartlar ve uyarılar",
  "title_en": "Cards and warnings",
  "states": [
   {
    "state": "quit_confirm_home",
    "tr": "Çıkış kartı (Ana ekran)",
    "en": "Quit card (Home)"
   },
   {
    "state": "quit_confirm_room_host",
    "tr": "Çıkış kartı (oda kurucusu)",
    "en": "Quit card (room host)"
   },
   {
    "state": "quit_confirm_room_client",
    "tr": "Çıkış kartı (oda üyesi)",
    "en": "Quit card (room member)"
   },
   {
    "state": "quit_confirm_switch_menu",
    "tr": "Çıkış kartı (Switch menü)",
    "en": "Quit card (Switch menu)"
   },
   {
    "state": "quit_confirm_single",
    "tr": "Çıkış kartı (tek oyuncu)",
    "en": "Quit card (single)"
   },
   {
    "state": "match_leave_guard",
    "tr": "Maçtan çıkma uyarısı",
    "en": "Leave guard"
   },
   {
    "state": "home_problem",
    "tr": "Sorun kartı",
    "en": "Problem card"
   },
   {
    "state": "lan_switch_ldn_card_full",
    "tr": "Switch yerel kablosuz: oda dolu",
    "en": "LDN card: full"
   },
   {
    "state": "lan_switch_ldn_card_mitm",
    "tr": "Switch yerel kablosuz: kimlik uyarısı",
    "en": "LDN card: mitm"
   }
  ]
 },
 {
  "id": "replays",
  "title_tr": "Tekrarlar",
  "title_en": "Replays",
  "states": [
   {
    "state": "replays",
    "tr": "Liste",
    "en": "List"
   },
   {
    "state": "replays_empty",
    "tr": "Boş liste",
    "en": "Empty"
   },
   {
    "state": "replays_video",
    "tr": "Video dışa aktarma",
    "en": "Video export"
   },
   {
    "state": "replays_video_running",
    "tr": "Video çalışıyor",
    "en": "Video running"
   },
   {
    "state": "match_replay",
    "tr": "Tekrar oynatma çubuğu",
    "en": "Replay bar"
   }
  ]
 },
 {
  "id": "match",
  "title_tr": "Maç ekranı (oyun tuşları oyunundur)",
  "title_en": "Match screen (the pad plays the game)",
  "states": [
   {
    "state": "match",
    "tr": "Maç",
    "en": "Match"
   },
   {
    "state": "match_karne",
    "tr": "Karne",
    "en": "Report card"
   },
   {
    "state": "match_bahis_open_pad",
    "tr": "Bahis (kumanda)",
    "en": "Bet (pad)"
   },
   {
    "state": "match_bahis_guest_pad",
    "tr": "Bahis (misafir)",
    "en": "Bet (guest)"
   },
   {
    "state": "match_ok_reminder",
    "tr": "Tamam hatırlatması",
    "en": "OK reminder"
   },
   {
    "state": "booting",
    "tr": "Açılıyor",
    "en": "Booting"
   }
  ]
 }
]''')

PROBLEMS = json.loads(r'''[
 {
  "id": "D-01",
  "screen_ids": [
   "room"
  ],
  "screens_tr": "Oda (kurucu, kimse katılmamışken)",
  "screens_en": "Room (host, nobody joined yet)",
  "title_tr": "Oda açılınca odak görünmüyor",
  "title_en": "The room opens with no visible focus",
  "detail_tr": "'Maça Başla' kapalıyken odak o kapalı düğmeye gidiyor ve hiçbir yerde sarı çerçeve yok. İlk ↓ tuşu doğrudan sağ üstteki 'Tekrarlar' düğmesine atlıyor; ← ve → hiçbir şey yapmıyor. 'Açılıyor…' sırasında da aynı.",
  "detail_en": "While 'MAÇA BAŞLA' is disabled the start focus sits on that disabled button and no ring is drawn. The first Down jumps to the top-right 'Tekrarlar' pill; Left and Right do nothing. Same while it says 'AÇILIYOR…'.",
  "O": 5,
  "E": 2,
  "workaround_tr": "↓ tuşuna bas, sonra istediğin yere git.",
  "workaround_en": "Press Down once, then move on.",
  "evidence": [
   "room_host_alone@1280x720",
   "room_host_alone@1920x1080",
   "room_host_alone@800x600",
   "room_starting@1280x720"
  ]
 },
 {
  "id": "D-02",
  "screen_ids": [
   "controls"
  ],
  "screens_tr": "Kontroller (Ayarlar alt sayfası)",
  "screens_en": "Controls",
  "title_tr": "Y ve SELECT tuş atama düğmelerine kumandayla gidilemiyor",
  "title_en": "The Y and SELECT binding buttons cannot be reached with the pad",
  "detail_tr": "Sağdaki 8 'Değiştir' düğmesinin 6'sına gidiliyor; son satırdaki Y ve Seç (SELECT) düğmelerine hiçbir yön tuşu yolu varmıyor (1280×720 ve Switch; 800×600'de gidiliyor).",
  "detail_en": "Of the 8 'Değiştir' buttons six are reachable; the last row (Y and SELECT) has no D-pad path (1280x720 and Switch layout; at 800x600 they are reachable).",
  "O": 2,
  "E": 3,
  "workaround_tr": "Fare, dokunmatik ekran ya da klavye. TV'de Switch'te yalnız kumandayla yapılamıyor.",
  "workaround_en": "Mouse, touch or keyboard. On a docked Switch it cannot be done with the pad alone.",
  "evidence": [
   "controls@1280x720",
   "controls_switch@1280x720",
   "controls_listen@1280x720"
  ]
 },
 {
  "id": "D-03",
  "screen_ids": [
   "controls"
  ],
  "screens_tr": "Kontroller (Ayarlar alt sayfası)",
  "screens_en": "Controls",
  "title_tr": "Oyuncu listesi ile tuş listesi arasında ← → çalışmıyor",
  "title_en": "Left/Right does not cross between the player list and the binding list",
  "detail_tr": "Soldaki P1…P8 listesinden → ile sağdaki 'Değiştir' düğmelerine geçilmiyor, geri de ← ile dönülmüyor. Yukarı/aşağı sırası bazen beklenmedik satıra atlıyor. (Bilinen kayıt: CILA2UI-2.)",
  "detail_en": "Right from a P row does nothing and Left from a binding button does not return to the list; Up/Down sometimes jumps to an unexpected row (known: CILA2UI-2).",
  "O": 4,
  "E": 1,
  "workaround_tr": "Yukarı/aşağı ile dolaş.",
  "workaround_en": "Use Up/Down.",
  "evidence": [
   "controls@1280x720",
   "controls@1920x1080",
   "controls@800x600"
  ]
 },
 {
  "id": "D-04",
  "screen_ids": [
   "lan",
   "internet"
  ],
  "screens_tr": "LAN ve İnternet listeleri",
  "screens_en": "LAN and Internet lists",
  "title_tr": "'Oda Kur' düğmesinden → ile odalar listesine geçilmiyor",
  "title_en": "Right from 'Oda Kur' does not enter the room list",
  "detail_tr": "Sol panelden (Oda Kur, oda adı, gecikme) sağdaki oda satırlarına yalnız ↑/↓ ile ve dolambaçlı gidiliyor; → ve ← sütunlar arasında çalışmıyor (LAN ve İnternet, geniş ve 1280×720).",
  "detail_en": "From the left panel (Oda Kur, room name, latency) the room rows are reachable only by Up/Down detours; Left/Right does not cross between the two columns (LAN and Internet, wide and 1280x720). Confirmed by seek: 'Oda Kur' Right and 'Dolu' Left stay; 'Maç sürüyor' Left reaches the latency '+' only on some paths.",
  "O": 4,
  "E": 1,
  "workaround_tr": "↑/↓ ile dolaş.",
  "workaround_en": "Use Up/Down.",
  "evidence": [
   "lan@1280x720",
   "lan@1920x1080",
   "internet@1280x720",
   "internet@1920x1080",
   "lan_switch_ldn@1280x720"
  ]
 },
 {
  "id": "D-05",
  "screen_ids": [
   "lan"
  ],
  "screens_tr": "LAN listesi (dar pencere)",
  "screens_en": "LAN list (narrow window)",
  "title_tr": "800×600'de 'Oda Kur' paneline kumandayla gidilemiyor",
  "title_en": "At 800x600 the 'Kendi odanı kur' panel cannot be reached with the pad",
  "detail_tr": "Dar pencerede 'Oda Kur', oda adı alanı ve gecikme − / + düğmeleri hiçbir yön tuşu yolundan seçilemiyor; yalnız sağdaki oda satırları seçiliyor. Oda kurmak için fare gerekiyor.",
  "detail_en": "In the narrow layout 'Oda Kur', the room-name field and the latency -/+ buttons have no D-pad path; only the room rows on the right are selectable. Creating a room needs the mouse.",
  "O": 2,
  "E": 3,
  "workaround_tr": "Pencereyi büyüt (1280×720 ve üstünde sorun yok) ya da fare kullan.",
  "workaround_en": "Make the window larger (fine from 1280x720) or use the mouse.",
  "evidence": [
   "lan@800x600",
   "lan_switch@800x600",
   "lan_switch_ldn@800x600",
   "lan_party@800x600"
  ]
 },
 {
  "id": "D-06",
  "screen_ids": [
   "room"
  ],
  "screens_tr": "Oda (dar pencere)",
  "screens_en": "Room (narrow window)",
  "title_tr": "800×600'de oda sohbetine kumandayla gidilemiyor",
  "title_en": "At 800x600 the room chat cannot be reached with the pad",
  "detail_tr": "Sohbet yazı alanı ve gönder düğmesi seçilemiyor; ayrıca sohbet kutusu dar pencerede düğmenin üstüne biniyor.",
  "detail_en": "The chat input and send button have no D-pad path; in the narrow layout the chat box also overlaps its own panel.",
  "O": 2,
  "E": 2,
  "workaround_tr": "Fare ya da klavye.",
  "workaround_en": "Mouse or keyboard.",
  "evidence": [
   "room@800x600",
   "room_joiner@800x600",
   "room_party@800x600",
   "room_voice@800x600"
  ]
 },
 {
  "id": "D-07",
  "screen_ids": [
   "party"
  ],
  "screens_tr": "Parti Modu",
  "screens_en": "Party Mode",
  "title_tr": "Oyuncu kartının '×' düğmesinden → ile 'Bir tuşa bas' kartına geçilmiyor",
  "title_en": "Right from a player card's '×' does not reach the 'press a key to join' card",
  "detail_tr": "Üst sıradaki kartlar arasında ← → yarım çalışıyor: son '×'ten sağdaki boş katılma kartına, katılma kartından ← ile geri gidilemiyor.",
  "detail_en": "Left/Right works only partly across the top row: from the last '×' to the join card, and back from the join card, nothing happens.",
  "O": 3,
  "E": 1,
  "workaround_tr": "↑ ↓ ile dolaş.",
  "workaround_en": "Use Up/Down.",
  "evidence": [
   "party@1280x720",
   "party_switch@1280x720",
   "party_online@1280x720",
   "party@800x600"
  ]
 },
 {
  "id": "D-08",
  "screen_ids": [
   "advanced"
  ],
  "screens_tr": "Gelişmiş (Ayarlar alt sayfası)",
  "screens_en": "Advanced",
  "title_tr": "Gelişmiş sayfasında sütunlar arası ← → bazı satırlarda çalışmıyor",
  "title_en": "Advanced: Left/Right between columns is dead on some rows",
  "detail_tr": "'Bağlantıyı test et' ile sağ sütundaki 'Ağ oyununda menüye kendiliğinden gir', 'Günlüğü göster' ile sol sütundaki 'Farklı ağlardan…' arasında ← → hiçbir şey yapmıyor; 800×600'de daha çok satırda.",
  "detail_en": "'Bağlantıyı test et' <-> the right-hand 'Ağ oyununda menüye…' checkbox and 'Günlüğü göster' <-> the left 'Farklı ağlardan…' button do nothing on Left/Right; more rows at 800x600.",
  "O": 4,
  "E": 1,
  "workaround_tr": "↑ ↓ ile dolaş.",
  "workaround_en": "Use Up/Down.",
  "evidence": [
   "advanced@1280x720",
   "advanced@1920x1080",
   "advanced@800x600",
   "advanced_manual@1280x720"
  ]
 },
 {
  "id": "D-09",
  "screen_ids": [
   "voice"
  ],
  "screens_tr": "Sesli sohbet (Ayarlar alt sayfası)",
  "screens_en": "Voice chat",
  "title_tr": "Konuşma tuşu ('V') düğmesine → yalnız ikinci mikrofon satırından gidiliyor",
  "title_en": "The push-to-talk key button ('V') is reached by Right only from the second microphone row",
  "detail_tr": "Mikrofon listesinin ilk satırından → hiçbir şey yapmıyor; ikinci satırdan → tuş düğmesine gidiyor. Düğmeye başka tuşlarla da gidilebiliyor ama yol belli değil.",
  "detail_en": "Right from the first microphone row does nothing; from the second row it reaches the key button (a fresh seek finds the button, the walk did not: history-dependent). Confirmed by dpad0_verify.py.",
  "O": 2,
  "E": 1,
  "workaround_tr": "Önce ikinci satıra git ya da fare/klavye kullan.",
  "workaround_en": "Go to the second row first, or use mouse/keyboard.",
  "evidence": [
   "voice_board_v2@1280x720",
   "voice_board_v2@1920x1080"
  ]
 },
 {
  "id": "D-10",
  "screen_ids": [
   "about"
  ],
  "screens_tr": "Hakkında",
  "screens_en": "About",
  "title_tr": "Hakkında metninde odak çerçevesi yok; dar pencerede metne inilemiyor",
  "title_en": "About: the text pane has no visible focus; at 800x600 it cannot be reached",
  "detail_tr": "Sekmelerden ↓ ile metin alanına inince hiçbir çerçeve görünmüyor (metin kayıyor ama nerede olunduğu belli değil). 800×600'de ↓ hiçbir şey yapmıyor, metin kaydırılamıyor.",
  "detail_en": "Down from the tabs lands on an invisible scroll anchor (no ring); at 800x600 Down does nothing so the licence text cannot be scrolled with the pad.",
  "O": 2,
  "E": 1,
  "workaround_tr": "B ile kapat; metni fareyle kaydır.",
  "workaround_en": "B closes it; scroll with the mouse.",
  "evidence": [
   "about_octoblast@1280x720",
   "about_octoblast@800x600",
   "advanced_about@800x600"
  ]
 },
 {
  "id": "D-11",
  "screen_ids": [
   "settings"
  ],
  "screens_tr": "Ayarlar",
  "screens_en": "Settings",
  "title_tr": "Ayarlar'da üçüncü sütunun ilk düğmesinden ↑ 'Geri'ye değil ad alanına gidiyor; 800×600'de 'Ses seti 2' seçilemiyor",
  "title_en": "Settings: Up from the third column goes to the name field, not 'Geri'; at 800x600 'Ses seti 2' is unreachable",
  "detail_tr": "'Kontrolcüleri ve tuşları ayarla' üzerinde ↑ ad alanına gidiyor (bilinen kayıt REV-CILAUI-1). 800×600'de ses seti seçeneklerinden ortadaki (2) hiçbir yoldan seçilemiyor.",
  "detail_en": "Up from 'Kontrolcüleri ve tuşları ayarla' goes to the name field (known: REV-CILAUI-1). At 800x600 the middle 'Ses seti' choice (2) has no path.",
  "O": 3,
  "E": 1,
  "workaround_tr": "← ve ↑ ile dolaş; 2 için fare.",
  "workaround_en": "Use Left/Up; mouse for choice 2.",
  "evidence": [
   "settings@1280x720",
   "settings@800x600"
  ]
 },
 {
  "id": "D-12",
  "screen_ids": [
   "lan"
  ],
  "screens_tr": "LAN listesi (BIOS eksik uyarısı varken)",
  "screens_en": "LAN list (BIOS missing notice)",
  "title_tr": "BIOS eksik uyarısında ↑ ↓ ters yöne gidiyor",
  "title_en": "With the BIOS-missing notice Up/Down go the wrong way",
  "detail_tr": "'Tekrar kontrol et' ile 'Katıl' arasında ↑ aşağıdaki, ↓ yukarıdaki düğmeye gidiyor; ← → çalışmıyor.",
  "detail_en": "Between 'Tekrar kontrol et' and 'Katıl' Up goes to the item below and Down to the one above; Left/Right does nothing.",
  "O": 2,
  "E": 1,
  "workaround_tr": "Başka tuşa bas.",
  "workaround_en": "Press the other key.",
  "evidence": [
   "lan_bios_missing@1280x720"
  ]
 },
 {
  "id": "D-13",
  "screen_ids": [
   "home",
   "lan",
   "settings",
   "advanced",
   "controls",
   "party",
   "internet",
   "room"
  ],
  "screens_tr": "Birçok ekran",
  "screens_en": "Many screens",
  "title_tr": "Bir tuşla gidip ters tuşla geri dönülmüyor",
  "title_en": "The opposite key does not always come back",
  "detail_tr": "Örnek (Ana ekran): 'Ayşe' düğmesinden ↓ üçüncü karta gider, o karttan ↑ 'Çıkış'a gider. Bu, yan yana farklı sayıda düğme olan her ekranda var (en çok Ayarlar, Gelişmiş, Kontroller, LAN). Tek tek bir 'hata' sayılmaz ama alışması zor.",
  "detail_en": "Example (Home): Down from the 'Ayşe' pill goes to the third card, Up from that card goes to 'Çıkış'. This happens wherever rows have different numbers of items (most on Settings, Advanced, Controls, LAN).",
  "O": 4,
  "E": 1,
  "workaround_tr": "—",
  "workaround_en": "-",
  "evidence": [
   "home@1280x720",
   "settings@1280x720",
   "lan@1280x720"
  ]
 },
 {
  "id": "D-14",
  "screen_ids": [
   "lan",
   "internet"
  ],
  "screens_tr": "LAN ve İnternet listeleri",
  "screens_en": "LAN and Internet lists",
  "title_tr": "Katılınamayan oda satırları odağı tutuyor ama A bir şey yapmıyor",
  "title_en": "Rooms that cannot be joined still take the focus and A does nothing",
  "detail_tr": "'Dolu', 'Maç sürüyor', 'Farklı sürüm' ve 'Desteklemiyor' düğmelerine odak gidiyor, A'ya basınca hiçbir şey olmuyor (ses de yok). Oda listesi bu yüzden kumandayla gezerken gereksiz duraklar içeriyor.",
  "detail_en": "'Dolu', 'Maç sürüyor', 'Farklı sürüm' and 'Desteklemiyor' buttons take the focus, and A does nothing on them. The list has dead stops when walked with the pad.",
  "O": 4,
  "E": 1,
  "workaround_tr": "Üstten/alttan geç.",
  "workaround_en": "Move past them.",
  "evidence": [
   "lan@1280x720",
   "lan_party@1280x720",
   "internet@1280x720",
   "lan_switch_ldn@1280x720"
  ]
 },
 {
  "id": "D-15",
  "screen_ids": [
   "cards",
   "lan"
  ],
  "screens_tr": "LAN listesi (satır içi uyarı kartı)",
  "screens_en": "LAN list (inline warning card)",
  "title_tr": "LAN ekranındaki uyarı kartında B kartı kapatmıyor, ekrandan çıkarıyor",
  "title_en": "B on the LAN screen's inline warning card leaves the screen instead of closing the card",
  "detail_tr": "Ana ekrandaki Sorun kartında B kartı kapatır. LAN listesindeki 'Lokal oyun odası dolu' gibi kartlarda B doğrudan Ana ekrana geri götürüyor; kartı kapatmak için küçük '×' düğmesine gidip A'ya basmak gerekiyor.",
  "detail_en": "On Home the Sorun card closes with B. On the LAN list's own cards ('Lokal oyun odası dolu', identity warning, ...) B goes back out of the screen; closing the card needs the small cross button and A.",
  "O": 3,
  "E": 1,
  "workaround_tr": "'×' düğmesine git, A'ya bas.",
  "workaround_en": "Go to the cross button and press A.",
  "evidence": [
   "lan_switch_ldn_card_full@1280x720",
   "lan_switch_ldn_card_mitm@1280x720",
   "home_problem@1280x720"
  ]
 },
 {
  "id": "D-16",
  "screen_ids": [
   "lan",
   "voice",
   "settings",
   "advanced",
   "controls"
  ],
  "screens_tr": "Birçok ekran",
  "screens_en": "Many screens",
  "title_tr": "Aynı tuş, nereden gelindiğine göre farklı yere gidiyor",
  "title_en": "The same key goes to different places depending on how you arrived",
  "detail_tr": "Kumanda gezinmesi bir sütun boyunca ↑/↓ gidince başlangıçtaki yatay konumu hatırlıyor. Bu yüzden aynı düğmede aynı tuş bazen bir yere, bazen hiçbir yere gidiyor (örnek: Ses sayfasında 1. ve 2. mikrofon satırında →; LAN'da 'Maç sürüyor' ←). Her ekranda ayrı ayrı düzeltilemez; ImGui'nin kendi puanlamasından geliyor.",
  "detail_en": "ImGui's d-pad scoring remembers the horizontal position where a vertical run started, so one key on one item can lead to different targets (e.g. Right on microphone row 1 vs row 2; Left on 'Maç sürüyor' in LAN). 16 of 201 re-checked findings behaved differently from another history (10 more could not be re-checked).",
  "O": 3,
  "E": 1,
  "workaround_tr": "—",
  "workaround_en": "-",
  "evidence": [
   "voice_board_v2@1280x720",
   "lan@1280x720",
   "controls@800x600",
   "party@800x600"
  ]
 }
]''')
