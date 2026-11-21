# GnuChanVideoEditor

## Proje Bilgisi
- **Ad:** GnuChanVideoEditor
- **Dil:** C
- **GUI:** X11 (arayüz katmanı)
- **Build türü:** `makefile.py` (derleme ve kurulum)

## Hedef
- C ve X11 ile hafif bir video editör arayüzü geliştirmek.
- Ağır medya işlerini arayüzden ayrılmış bir **backend** katmanında yürütmek.
- **CPU ağırlıklı olmayan** bir yapı hedeflemek: decode/encode ve render/compositing işlerini mümkün olduğunca donanım hızlandırma (GPU/HW codec) ile yapmak.

## Mimari (UI / Backend Ayrımı)

### 1) UI (Frontend) - `src/ui`
- **Teknoloji:** C + X11 (Xlib/XCB)
- **Sorumluluklar:**
  - Pencere yönetimi, event loop, klavye/fare girdisi
  - Timeline, medya bin, oynatma kontrolleri, durum/ilerleme gösterimi
  - Backend’e komut gönderme (open, play, pause, seek, cut, export vb.)
  - Backend’den gelen önizleme/sunum çıktısını gösterme
- **İlke:** UI thread/event loop bloklanmamalı; ağır işler backend’e devredilmeli.

### 2) Backend (Engine) - `src/backend`
- Ayrı proses olarak çalışacak medya/render motoru (UI ile IPC üzerinden haberleşir).
- **Sorumluluklar:**
  - Medya prob/demux, decode, timeline/playback zamanlaması
  - Compositing, efekt/filtre uygulama, önizleme frame üretimi
  - Ses decode/miks/senkronizasyon ve çıktı
  - Export (encode/mux) işleri
- **CPU yükünü azaltma stratejisi:**
  - **HW decode:** FFmpeg + VA-API (Intel/AMD), uygun sistemlerde NVDEC; destek yoksa kontrollü fallback
  - **HW encode:** FFmpeg + VA-API / NVENC (mümkünse)
  - **GPU render/compositing:** OpenGL + GLX (shader tabanlı scale, dönüşüm, blend, renk dönüşümü)
  - **Zero-copy hedefi:** VA-API ↔ OpenGL interop (DRM PRIME / DMA-BUF) ile gereksiz kopyaları azaltma
  - **Sunum:** DRI3/Present uyumlu yol tercih edilmeli (ortam desteğine bağlı)

### 3) Ortak Katmanlar - `src/common`, `src/ipc`
- **`src/common`:** Paylaşılan tipler, hata kodları, zaman/timebase yardımcıları, loglama
- **`src/ipc`:** UI↔Backend mesaj/protokol tanımları
  - Komut kanalı: Unix Domain Socket (binary/struct veya basit mesaj formatı)
  - Büyük veri: ileride DMA-BUF fd passing; başlangıçta `memfd`/POSIX SHM + metadata (fallback)

## Planlanan Backend Bileşenleri

| Bileşen | Rol | Önerilen Teknoloji | Not |
|---|---|---|---|
| Medya I/O | Demux/mux, probe | FFmpeg (`libavformat`, `libavutil`) | Geniş format desteği |
| Decode/Encode | Video/ses codec | FFmpeg (`libavcodec`) + VA-API/NVDEC/NVENC | CPU dışı offload öncelikli |
| Video işleme | Dönüşüm/filtre | GPU shader (öncelik), gerekirse `libavfilter`/`libswscale` (fallback) | Preview yolunda CPU filtre zinciri minimize edilmeli |
| Timeline/Playback | NLE mantığı, seek, clock | Özel C motoru | Audio clock tabanlı A/V sync |
| Render/Compositing | Çoklu katman birleştirme, sunum | OpenGL + GLX (X11) | GPU ağırlıklı |
| Ses | Decode, miks, çıktı | FFmpeg (`libswresample`) + PipeWire (alt: PulseAudio/JACK) | Stabil buffer/latency yönetimi |
| Cache/Arka plan işleri | Thumbnail, waveform, proxy (gerekirse) | Worker thread/job queue | UI’yi bloklamadan, düşük öncelik |
| Proje verisi | Proje dosyası, medya indeksi | JSON + (ileride) SQLite | Clip/timeline/effect parametreleri |

## Dizin Yapısı (başlangıç)

```text
.
├── makefile.py
├── project.md
└── src/
    ├── ui/
    │   ├── main.c          # UI giriş noktası (X11)
    │   ├── ui_app.h/.c     # Uygulama durumu ve yaşam döngüsü
    │   ├── ui_window.h/.c  # X11 pencere/event loop
    │   └── ui_timeline.h/.c# Timeline görünümü (iskelet)
    ├── backend/
    │   ├── main.c          # Backend giriş noktası (ayrı proses)
    │   ├── engine.h/.c     # Oynatma/komut işleme motoru
    │   ├── media.h/.c      # Demux/decode (FFmpeg/HW accel iskeleti)
    │   └── renderer.h/.c   # GPU render/compositing iskeleti
    ├── ipc/
    │   ├── protocol.h      # Mesaj tipleri ve sabitler
    │   └── transport.h/.c  # UDS/SHM taşıma katmanı (iskelet)
    └── common/
        ├── types.h
        └── log.h/.c
```

## Yol Haritası

> **Güncel öncelik:** Önce **frontend (X11 UI)** geliştirilecek; backend medya/render/IPC implementasyonu temel UI oturduktan sonra ilerleyecek.

- [x] Aşama 0: Gereksinimlerin netleştirilmesi ve mimari plan
- [x] Aşama 1: Proje iskeleti (`src/`), `makefile.py`, temel UI/backend süreçleri ve IPC mesaj iskeleti
- [ ] Aşama 2 (öncelik): Frontend geliştirme
  - [ ] Ana pencere yerleşimi: toolbar, medya bin, önizleme alanı, timeline, durum çubuğu
  - [ ] Pencere yeniden boyutlandırma ve yeniden çizim (layout hesaplama)
  - [ ] Timeline etkileşimi: playhead sürükleme/tıklama, zoom/scroll iskeleti, track/clip görselleştirme
  - [ ] Temel kontroller: oynat/duraklat/seek butonları ve kısayollar (UI durumu)
  - [ ] Medya bin/proje paneli iskeleti ve durum/geri bildirim alanları
- [ ] Aşama 3: UI ↔ Backend IPC protokolü ve bağlantı akışı (UI hazır olduktan sonra)
- [ ] Aşama 4: FFmpeg tabanlı medya probe/open ve software decode ile temel oynatma boru hattı
- [ ] Aşama 5: OpenGL+GLX preview render yolu (UI’de gösterim)
- [ ] Aşama 6: VA-API HW decode entegrasyonu ve GPU path optimizasyonu (zero-copy hedefi)
- [ ] Aşama 7: Ses çıkışı (PipeWire) ve A/V senkronizasyon
- [ ] Aşama 8: Temel düzenleme işlemleri (cut/trim/split), proje kaydet/yükle
- [ ] Aşama 9: HW encode ile export ve performans iyileştirmeleri

## Notlar
- Öncelik: UI’nin akıcı kalması ve preview/export yollarında CPU yükünü minimize etmek.
- HW hızlandırma desteği sistem/driver/codec’a bağlıdır; backend yetenek tespiti (capability probing) yapmalıdır.
- Geliştirme sırasında önce doğruluk ve kararlı IPC, ardından HW offload ve zero-copy optimizasyonu ele alınmalıdır.

