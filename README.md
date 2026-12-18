# ESP32 + W5500 Ethernet MQTT & Maintenance Web Server

Firmware ESP32 berbasis PlatformIO (`Arduino` + FreeRTOS) untuk komunikasi Ethernet kabel menggunakan modul **W5500** dengan fitur **Dual-Target MQTT otomatis** dan **Web Maintenance berbasis NVS**.

Dirancang agar bisa dipakai secara *plug-and-play* dalam dua mode tanpa perlu mengganti konfigurasi ulang:
* **Direct ke laptop** (kabel Cat6 + adapter Ethernet/USB-LAN tanpa router)
* **Jaringan router stabil** (DHCP maupun Static IP)

---

## Fitur Utama

* **Remap SPI sisi kanan ESP32 (`VIN`–`EN`)** tanpa memakai strapping pin `D12`.
* **Hardware Reset (`RST`)** untuk mencegah register W5500 macet saat *soft reset* atau selesai *flash*.
* **State Machine + FreeRTOS 2 Core:**
  * **Core 0 (`taskButton`):** Memantau tombol `BOOT` (GPIO 0) untuk toggle mode Maintenance (tahan 3 detik), tetap responsif meski jaringan sedang *timeout*.
  * **Core 1 (`taskNetwork`):** Menjalankan seluruh operasi SPI W5500, DHCP/Static, MQTT, dan Web Server dalam satu task agar tidak terjadi tabrakan bus SPI.
* **Dual-Target MQTT Otomatis:**
  1. Prioritas 1: **`Ethernet.gatewayIP()`** (otomatis mengarah ke laptop pada mode *Shared to other computers*, umumnya `10.42.0.1`).
  2. Prioritas 2: **IP MQTT manual di NVS** (otomatis dipakai jika target 1 gagal, mis. saat terhubung ke router).
* **Auto-Maintenance & Auto-Recovery:**
  * Default boot ke `NORMAL_RUN` (Web Server **OFF**).
  * Jika semua target MQTT gagal 3 putaran, otomatis masuk `MAINT_AUTO` (Web Server **ON**) tanpa mengubah `maint` di NVS.
  * Tetap mencoba *reconnect* MQTT tiap 5 detik di *background* dan otomatis kembali ke `NORMAL_RUN` begitu broker aktif lagi.
* **DHCP dengan Fallback Static IP:** Mencoba DHCP selama 5 detik; jika gagal otomatis memakai Static IP dari NVS (default `192.168.0.177`) agar Web Maintenance tetap bisa diakses.

---

## Wiring Hardware (ESP32 Sisi `VIN` – `EN` ke W5500)

| Pin W5500 | Pin ESP32 | Keterangan |
| :--- | :--- | :--- |
| **5V** | **VIN** | Pastikan modul W5500 punya pin `5V` (regulator 3.3V onboard). Jangan sambung 5V ke modul 3.3V-only. |
| **GND** | **GND** | Ground bersama |
| **SCK / SCLK** | **D14** | GPIO 14 (SPI Clock) |
| **MOSI** | **D13** | GPIO 13 (SPI MOSI) |
| **MISO** | **D27** | GPIO 27 (menghindari *strapping pin* `D12`) |
| **CS / SCS** | **D26** | GPIO 26 (Chip Select) |
| **RST** | **D25** | GPIO 25 (Hardware Reset, *active LOW*) |
| **INT** | *(Tidak disambung)* | Library `Ethernet.h` bekerja dengan mode *polling* |

> **Catatan:** Pastikan kabel power terpasang ke pin **`VIN`** (sisi atas dekat port USB), bukan pin **`VN`** (GPIO 39, *input-only* di dekat `EN`).

---

## Konfigurasi PlatformIO

`platformio.ini`:

```ini
[env:esp32dev]
platform = espressif32@6.9.0
board = esp32dev
framework = arduino
monitor_speed = 115200
lib_deps =
    arduino-libraries/Ethernet@^2.0.2
    knolleary/PubSubClient@^2.8
```

### Catatan Kompatibilitas `espressif32@6.9.0`

Pada core Arduino-ESP32 v2.x, library `arduino-libraries/Ethernet` menghasilkan error:

```text
error: cannot declare variable 'server' to be of abstract type 'EthernetServer'
```

Hal ini disebabkan `Server::begin(uint16_t port=0)` bersifat *pure virtual* di core ESP32. Kode sudah menyertakan wrapper `ESP32EthernetServer` untuk mengatasinya tanpa perlu mengganti library.

### Build, Upload & Monitor

```bash
pio run -t upload
pio device monitor -b 115200
```

---

## Ringkasan State Machine

| State | Kondisi Masuk | Web Server | MQTT |
| :--- | :--- | :--- | :--- |
| `NET_INIT` | Boot awal / kabel LAN dilepas | OFF | OFF |
| `NORMAL_RUN` | Link OK & `maint=0` | OFF | Aktif (rotasi Gateway → Manual) |
| `MAINT_AUTO` | Semua target MQTT gagal 3 putaran | ON | Retry pelan tiap 5 detik (auto-recovery) |
| `MAINT_MANUAL` | NVS `maint=1` (via tombol `BOOT` tahan 3 dtk atau web form) | ON | OFF |

---

## Setup Laptop sebagai Direct Server (Tanpa Router)

Saat ESP32 dicolok langsung ke laptop menggunakan kabel Cat6, laptop berperan sebagai **DHCP server + gateway (`10.42.0.1`)** menggunakan fitur **Shared to other computers** di NetworkManager sekaligus menjalankan broker MQTT (mis. Docker Mosquitto).

### 1. Cek Nama Interface Ethernet

Colokkan adapter USB-LAN atau kabel Ethernet ke laptop, lalu jalankan:

```bash
ip -br link
```

Catat nama interface kabel yang digunakan (contoh: `enp0s20f0u2c2`, `enp1s0`, atau `eth0`). Pada contoh perintah di bawah, ganti `enp0s20f0u2c2` dengan nama interface kamu.

### 2. Pastikan `dnsmasq` Tersedia untuk NetworkManager

NetworkManager membutuhkan `dnsmasq` agar mode *Shared to other computers* bisa membagikan IP DHCP ke ESP32.

**Ubuntu:**
Biasanya `dnsmasq-base` sudah terpasang otomatis sebagai dependensi NetworkManager. Cek dengan:

```bash
dpkg -l dnsmasq-base
```

Jika belum terpasang:

```bash
sudo apt update && sudo apt install dnsmasq-base
```

*(Jika paket `dnsmasq` penuh ikut terpasang dan berjalan sebagai service mandiri hingga bentrok port `53`/`67`, nonaktifkan service standalone-nya agar NetworkManager bisa menjalankannya sendiri: `sudo systemctl disable --now dnsmasq`.)*

**CachyOS (Arch-based):**
Cek apakah paket `dnsmasq` sudah terpasang:

```bash
pacman -Qi dnsmasq
```

Jika belum ada, pasang lewat `pacman`:

```bash
sudo pacman -S dnsmasq
```

> **Penting:** Jangan jalankan `systemctl enable dnsmasq`. NetworkManager akan menjalankan `dnsmasq` secara otomatis hanya pada interface yang memakai mode *Shared*.

### 3. Aktifkan Mode *Shared to other computers*

#### Opsi A — Lewat GUI

**Ubuntu (GNOME):**
1. Buka **Settings → Network**.
2. Klik ikon roda gigi pada koneksi **Wired / Ethernet** yang dipakai.
3. Buka tab **IPv4**, pilih **Shared to other computers**.
4. Klik **Apply**, lalu matikan dan nyalakan kembali koneksi Ethernet tersebut.

**CachyOS (KDE Plasma):**
1. Klik ikon **Networks** di system tray.
2. Pada koneksi Ethernet yang dipakai, klik **Configure...**.
3. Buka tab **IPv4**, ubah **Method** menjadi **Shared to other computers**.
4. Klik **Apply**, lalu **Disconnect** dan **Connect** ulang.

#### Opsi B — Lewat CLI (`nmcli`, berlaku di Ubuntu & CachyOS)

```bash
nmcli con show
nmcli con modify "NAMA_KONEKSI" ipv4.method shared
nmcli con up "NAMA_KONEKSI"
```

#### Verifikasi Mode *Shared* & `dnsmasq`

```bash
ip -4 addr show dev enp0s20f0u2c2
pgrep -a dnsmasq
```

Hasil yang diharapkan:
* Interface menampilkan alamat **`inet 10.42.0.1/24`**.
* `pgrep -a dnsmasq` menampilkan proses `dnsmasq` milik NetworkManager yang *bind* ke `10.42.0.1` / interface tersebut.

---

### 4. Cek & Ekspos Port `67/udp` (DHCP) dan `1883/tcp` (MQTT)

#### A. Pastikan Broker MQTT (Docker / Mosquitto) Terbuka ke Jaringan

Pada `docker-compose.yml`, pastikan port di-bind ke semua interface — bukan hanya `127.0.0.1`:

```yaml
ports:
  - "1883:1883"
# Hindari "127.0.0.1:1883:1883" karena ESP32 tidak akan bisa mengaksesnya
```

Untuk **Eclipse Mosquitto 2.x**, pastikan file konfigurasi `mosquitto.conf` memiliki listener pada semua interface (tambahkan autentikasi jika dipakai di luar pengujian lokal):

```conf
listener 1883 0.0.0.0
allow_anonymous true
```

#### B. Verifikasi Port yang Sedang Listening

```bash
sudo ss -tlnp | grep 1883
sudo ss -ulnp | grep ':67 '
```

Hasil yang diharapkan:
* Port `1883` berstatus `LISTEN` pada `0.0.0.0:1883` atau `*:1883` (bukan `127.0.0.1:1883`).
* Port `67` (UDP) aktif dipegang oleh `dnsmasq` saat koneksi Ethernet *Shared* sedang terhubung.

#### C. Izinkan Port di Firewall (`ufw`)

Pada **CachyOS**, `ufw` umumnya aktif secara default sehingga paket DHCP (`67/udp`) dan MQTT (`1883/tcp`) akan diblokir jika belum diizinkan. Pada **Ubuntu**, cek terlebih dahulu apakah `ufw` aktif:

```bash
sudo ufw status
```

Jika statusnya `active` (pada Ubuntu maupun CachyOS), jalankan:

```bash
sudo ufw allow in on enp0s20f0u2c2 to any port 67 proto udp
sudo ufw allow in on enp0s20f0u2c2 to any port 1883 proto tcp
sudo ufw status verbose
```

*Verifikasi:* Reset ESP32 lalu pantau Serial Monitor (`115200`). Di log seharusnya muncul `[ETH] DHCP Berhasil.`, `[ETH] IP Address : 10.42.0.x`, `[ETH] Gateway : 10.42.0.1`, dan `[MQTT] Menghubungkan ke 10.42.0.1 (Gateway)... BERHASIL`.

---

## (Opsional) Kunci Nama Interface agar Tidak Hilang Saat Pindah Port USB

Pada Linux, nama interface USB-LAN (mis. `enp0s20f0u2c2`) mengikuti jalur port USB fisik. Jika adapter dipindah ke port USB lain, namanya akan berubah sehingga aturan `ufw` dan profil *Shared* di NetworkManager bisa tidak cocok lagi.

Untuk menguncinya ke adapter berdasarkan MAC address:

1. **Lihat MAC address adapter USB-LAN:**
   ```bash
   ip link
   ```
   Catat nilai `link/ether` pada adapter tersebut (contoh di bawah memakai `aa:bb:cc:dd:ee:ff` — ganti dengan MAC asli adapter kamu).

2. **Buat aturan `systemd.link` agar nama interface selalu `esp-lan0`:**
   ```bash
   sudo tee /etc/systemd/network/10-esp-lan.link << 'EOF'
   [Match]
   MACAddress=aa:bb:cc:dd:ee:ff

   [Link]
   Name=esp-lan0
   EOF
   sudo udevadm control --reload
   ```
   Cabut dan colokkan kembali adapter (boleh langsung di port USB berbeda).
   *Verifikasi:* `ip -br link` kini menampilkan **`esp-lan0`** di port USB mana pun.

3. **Ikat profil NetworkManager ke MAC address:**
   ```bash
   nmcli con modify "NAMA_KONEKSI" connection.interface-name "" 802-3-ethernet.mac-address AA:BB:CC:DD:EE:FF
   nmcli con up "NAMA_KONEKSI"
   ```
   *Verifikasi:* `nmcli con show "NAMA_KONEKSI" | grep -E 'interface-name|mac-address'` menunjukkan `interface-name` kosong (`--`) dan `mac-address` sesuai adapter.

4. **Perbarui aturan `ufw` ke `esp-lan0`:**
   ```bash
   sudo ufw allow in on esp-lan0 to any port 67 proto udp
   sudo ufw allow in on esp-lan0 to any port 1883 proto tcp
   sudo ufw status numbered
   ```
   Hapus aturan lama yang masih menyebut `enp0s20f0u2c2` dengan `sudo ufw delete NOMOR_BARIS` (urutkan dari nomor terbesar ke terkecil).
   *Verifikasi:* `sudo ufw status` hanya menampilkan aturan pada `esp-lan0`, dan koneksi tetap `10.42.0.1` saat pindah port USB.

---

## Pengujian End-to-End

1. **Cek Serial Monitor:**
   ```bash
   pio device monitor -b 115200
   ```
   Pastikan ESP32 mendapat IP `10.42.0.x`, masuk `NORMAL_RUN`, dan mulai melakukan publish JSON setiap 5 detik.

2. **Subscribe data MQTT dari laptop:**
   *(Pasang client jika belum ada: `sudo apt install mosquitto-clients` di Ubuntu, atau `sudo pacman -S mosquitto` di CachyOS.)*
   ```bash
   mosquitto_sub -h 10.42.0.1 -t "esp32/w5500/test" -v
   ```
   *Verifikasi:* Pesan `{"device":"esp32-w5500","count":...,"uptime":...}` masuk setiap 5 detik.

3. **Tes tanpa Wi-Fi:**
   Matikan Wi-Fi laptop dan pastikan pesan di `mosquitto_sub` tetap masuk melalui `10.42.0.1`.

4. **Tes Web Maintenance:**
   Tahan tombol **`BOOT` (GPIO 0)** selama **3 detik** hingga ESP32 reboot masuk `MAINT_MANUAL`, lalu buka `http://10.42.0.x` (sesuai IP di Serial Monitor) di browser untuk mengubah Static IP fallback atau IP MQTT manual.

---

## Troubleshooting Cepat

| Gejala | Kemungkinan Penyebab | Solusi |
| :--- | :--- | :--- |
| `[ETH] DHCP Gagal.` dan di KDE/NetworkManager terlihat `↓ > 0 B/s, ↑ 0 B/s` | `ufw` memblokir `67/udp` atau `dnsmasq` belum terpasang/jalan | Cek `pgrep -a dnsmasq` dan tambahkan `ufw allow in on <iface> to any port 67 proto udp`. |
| `[MQTT] GAGAL (rc=-2)` | Port `1883/tcp` diblokir firewall, beda subnet, atau broker hanya *listen* di `127.0.0.1` | Cek `sudo ss -tlnp \| grep 1883`, ubah binding Docker ke `1883:1883`, dan buka `1883/tcp` di `ufw`. |
| MQTT jalan saat Wi-Fi aktif, tapi putus saat Wi-Fi mati | Target MQTT masih mengarah ke IP Wi-Fi manual (`wlan0`), bukan `10.42.0.1` | Pastikan `10.42.0.1` terjangkau dan log menunjukkan `(Gateway)` sebagai target aktif. |
| Konfigurasi hilang setelah pindah port USB | Nama interface berubah oleh *Predictable Network Interface Names* | Gunakan aturan `systemd.link` + bind MAC address pada NetworkManager dan arahkan `ufw` ke `esp-lan0`. |
| `[ETH] ERROR: W5500 tidak terdeteksi!` | Kabel SPI longgar/terbalik atau power tidak sesuai | Cek ulang wiring `D14/D27/D13/D26/D25`, serta pastikan pin `VIN` (bukan `VN`) dan modul W5500 mendukung 5V. |
| `dnsmasq` bentrok / gagal aktif di mode *Shared* | Service standalone `dnsmasq` aktif bersamaan | Jalankan `sudo systemctl disable --now dnsmasq`, lalu *Disconnect/Connect* ulang interface LAN. |
| `cannot declare variable 'server' to be of abstract type 'EthernetServer'` | Ketidakcocokan `arduino-libraries/Ethernet` dengan Arduino-ESP32 v2.x | Pastikan wrapper `ESP32EthernetServer` dipakai untuk mendeklarasikan `server(80)`. |
