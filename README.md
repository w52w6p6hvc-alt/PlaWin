# PlaWin

iPhone için, Winlator'dan esinlenen deneysel bir Windows programı çalıştırıcısı. Wine kullanmaz; kendi x86 yorumlayıcısı vardır.

## Şu an çalışan
- Konteyner oluşturma, .exe ekleme, konsol çıktısı
- Basit 32-bit x86 konsol programları (JIT gerekmez)
- ExitProcess, GetStdHandle, WriteFile, WriteConsoleA, lstrlenA, MessageBoxA

## Çalışmayan
Oyunlar, grafik arayüz, 64-bit, FPU/SSE, C çalışma zamanı kullanan programlar.

## IPA derleme
GitHub > Actions > Build IPA > PlaWin-ipa dosyasını indir. İmzasızdır; SideStore, AltStore veya Sideloadly ile yükle.
macOS'ta elle: `sh build.sh`
