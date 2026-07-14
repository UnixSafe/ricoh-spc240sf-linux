<div align="center">

# 🖨️ Ricoh Aficio SP C240SF Linux Driver

**Open-source Linux printer driver for the Ricoh Aficio SP C240SF colour laser MFP**

Native CUPS raster filter written in C, with USB auto-detection, colour printing
and duplex support for Zorin OS, Ubuntu and Debian-based Linux distributions.

[![Linux](https://img.shields.io/badge/Linux-supported-FCC624?logo=linux&logoColor=111)](https://www.kernel.org/)
[![Zorin OS](https://img.shields.io/badge/Zorin_OS-tested-15A6F0)](https://zorin.com/os/)
[![Ubuntu](https://img.shields.io/badge/Ubuntu-compatible-E95420?logo=ubuntu&logoColor=white)](https://ubuntu.com/)
[![Debian](https://img.shields.io/badge/Debian-compatible-A81D33?logo=debian&logoColor=white)](https://www.debian.org/)
[![CUPS](https://img.shields.io/badge/CUPS-raster_filter-1B365D)](https://openprinting.github.io/cups/)
[![License](https://img.shields.io/badge/License-GPL--2.0--or--later-blue.svg)](LICENSE)

[Guide français](#francais) ·
[English guide](#english) ·
[Installation](#quick-installation) ·
[Compatibility](#compatibility) ·
[Troubleshooting](#troubleshooting) ·
[Technical documentation](#reverse-engineering-and-ddst-documentation)

</div>

---

Looking for a **Ricoh Aficio SP C240SF driver for Linux**? This repository
provides a working native CUPS filter for the **RICOH SP C240SF / SPC240SF**.
It converts the standard Linux printing raster into the printer's proprietary
DDST protocol and sends it over USB or a network socket.

<a id="francais"></a>

## 🇫🇷 Guide en français

Ce dépôt fournit un **pilote Linux open source pour la Ricoh Aficio SP C240SF**.
Il permet à Zorin OS, Ubuntu et Debian de convertir les documents des
applications Linux en flux DDST compris par l'imprimante. Le pilote natif
`rastertoddst` est écrit en C et s'intègre au système d'impression CUPS.

### Fonctionnalités

- Installation automatisée du pilote, du PPD et de la règle USB.
- Détection immédiate d'une Ricoh SP C240SF déjà connectée et allumée.
- Création ou mise à jour automatique de la file `RicohSPC240SF`.
- Impression A4 en noir et blanc à 600 dpi.
- Prise en charge des quatre plans couleur K, Y, M et C.
- Impression recto verso bord long sur les paires de pages complètes.
- Choix du format, du bac, du type de papier, de la couleur et du recto verso.
- Connexion USB ou réseau avec une adresse `socket://IP:9100`.

### État de compatibilité

| Fonction | État | Détail |
|---|---:|---|
| Zorin OS | ✅ Testé | Installation native et impression physique par USB. |
| Ubuntu / Debian | ✅ Compatible | Utilise les paquets standards CUPS, udev et JBIG. |
| USB | ✅ Testé | Détection automatique de l'identifiant `05ca:042a`. |
| A4 noir et blanc | ✅ Testé | Page physique imprimée avec succès. |
| Couleur CMYK | 🧪 En validation | Le flux de test DDST est imprimé en couleur ; le rendu couleur de certains PDF est en cours de correction. |
| Recto verso bord long | ✅ Testé | Travail physique de deux pages imprimé avec succès. |
| Nombre impair de pages en duplex | ⚠️ Expérimental | La dernière face blanche n'est pas encore synthétisée. |
| Scanner | ❌ Non inclus | Le pilote fonctionnel concerne actuellement l'impression. |

### Installation USB recommandée

Allumez l'imprimante, branchez le câble USB, puis ouvrez un terminal :

```bash
git clone https://github.com/UnixSafe/ricoh-spc240sf-linux.git
cd ricoh-spc240sf-linux
sudo ./install.sh
```

Le script installe les dépendances, compile le filtre natif, vérifie le PPD,
déploie les fichiers système, trouve l'imprimante USB et configure la file
`RicohSPC240SF`. Il peut ensuite envoyer une page de test si vous le souhaitez.

### Installation réseau

Remplacez l'adresse d'exemple par celle de votre imprimante :

```bash
sudo ./install.sh socket://192.168.1.42:9100
```

### Vérification

```bash
lpstat -p RicohSPC240SF -v RicohSPC240SF
lpoptions -p RicohSPC240SF
lp -d RicohSPC240SF /usr/share/cups/data/testprint
```

Le modèle affiché doit être
`Ricoh Aficio SP C240SF DDST (rastertoddst)`. N'utilisez pas les anciennes
files PostScript génériques éventuellement créées automatiquement par Linux :
elles ne produisent pas le protocole DDST attendu par cette imprimante.

### Dépannage rapide

Si le travail est marqué comme terminé mais qu'aucune feuille ne sort :

```bash
lpinfo -v | grep -Ei 'usb:|ricoh|c240'
sudo ./install.sh
sudo cupsctl --debug-logging
sudo tail -n 200 /var/log/cups/error_log
```

CUPS reste la couche d'impression native de Linux : il transforme le PDF en
raster, lance `rastertoddst`, puis transporte le flux DDST par USB ou réseau.
Le mode `raw` est réservé aux fichiers `.ddst` déjà générés ; il ne faut jamais
envoyer directement un PDF avec l'option `-o raw`.

<a id="english"></a>

## 🇬🇧 English guide

## Highlights

- Native, fast `rastertoddst` C filter integrated with the Linux printing system.
- Automatic detection of an already connected USB Ricoh SP C240SF.
- Colour CMYK and monochrome printing at 600 dpi.
- Long-edge duplex printing for complete page pairs.
- PPD options for paper size, input tray, media type, colour and duplex.
- Automatic CUPS queue creation and udev registration on later reconnects.
- Network/JetDirect installation through an explicit `socket://` URI.
- Strict DDST stream validator and documented reverse-engineered wire format.
- Debian package build support.

## Compatibility

| Feature | Status | Notes |
|---|---:|---|
| Zorin OS | ✅ Tested | Native installation and physical USB printing validated. |
| Ubuntu / Debian-based Linux | ✅ Compatible | Uses standard Debian packages, CUPS and udev. |
| USB connection | ✅ Tested | Automatic detection of USB ID `05ca:042a`. |
| Network printing | 🧪 Available | Configure a `socket://PRINTER_IP:9100` URI; not yet physically validated. |
| A4 monochrome | ✅ Tested | Physical page printed successfully. |
| A4 colour CMYK | 🧪 Under validation | A synthetic DDST colour page printed successfully; colour rendering from some application PDFs is being corrected. |
| Two-page long-edge duplex | ✅ Tested | Physical recto-verso job printed successfully. |
| Odd-page duplex jobs | ⚠️ Experimental | The final synthetic blank side is not implemented yet. |
| Other paper sizes and trays | 🧪 To validate | Exposed by the PPD but not all tested on hardware. |
| Scanner | ❌ Not included | This repository currently provides the printer driver. |

Physical printer validation was performed on **2026-07-14** with a Ricoh
Aficio SP C240SF connected over USB. Monochrome, synthetic colour and paired
duplex protocol tests succeeded; application-level PDF colour is still being
refined.

## Quick installation

### USB — recommended

Power on the printer, connect its USB cable, then run:

```bash
git clone https://github.com/UnixSafe/ricoh-spc240sf-linux.git
cd ricoh-spc240sf-linux
sudo ./install.sh
```

The installer:

1. installs the required compiler, CUPS and JBIG packages;
2. builds and validates the native `rastertoddst` filter;
3. installs the filter, PPD and udev rule;
4. detects the connected Ricoh SP C240SF;
5. creates or refreshes the `RicohSPC240SF` print queue;
6. verifies the installed binary and offers an optional test page.

The legacy USB-specific command remains available and calls the same installer:

```bash
sudo ./install-usb.sh
```

### Network / Ethernet

Replace the example address with the printer's IP:

```bash
sudo ./install.sh socket://192.168.1.42:9100
```

### Verify the installation

```bash
lpstat -p RicohSPC240SF -v RicohSPC240SF
lpoptions -p RicohSPC240SF
lp -d RicohSPC240SF /usr/share/cups/data/testprint
```

The expected device URI starts with either `usb://RICOH/` or `socket://`.

## How it works

```text
Linux application
      ↓ PDF / PostScript
CUPS rasterisation
      ↓ CUPS Raster
rastertoddst native C filter
      ↓ Ricoh DDST + JBIG CMYK planes
CUPS USB or network backend
      ↓
Ricoh Aficio SP C240SF
```

CUPS is the native printing integration used by Zorin OS, Ubuntu and Debian.
It prepares the raster job and invokes this project's compiled filter. The
filter then generates the proprietary Ricoh DDST stream expected by the
printer firmware. No custom Linux kernel USB driver is required.

Raw mode is only useful when sending an already generated `.ddst` file during
protocol testing. Never send a PDF, PostScript document or CUPS raster with
`-o raw`, because the printer expects DDST bytes in that mode.

## Troubleshooting

### The job completes in CUPS but no page is printed

Make sure the correct custom queue is being used:

```bash
lpstat -p RicohSPC240SF -v RicohSPC240SF
lpoptions -p RicohSPC240SF
```

The model should be `Ricoh Aficio SP C240SF DDST (rastertoddst)`. Generic
PostScript queues created automatically for this printer will not produce the
required DDST protocol.

### The USB printer is not detected

Power-cycle the printer, reconnect the cable and check CUPS discovery:

```bash
lpinfo -v | grep -Ei 'usb:|ricoh|c240'
sudo ./install.sh
```

### Inspect CUPS logs

```bash
sudo cupsctl --debug-logging
sudo tail -n 200 /var/log/cups/error_log
```

Look for `rastertoddst` in the job filter chain and verify that the job uses
the `RicohSPC240SF` queue.

## Manual installation

```bash
sudo apt install build-essential pkg-config \
    cups cups-filters libcups2-dev libcupsimage2-dev libjbig-dev
make clean all
sudo make install
sudo lpadmin -p RicohSPC240SF -E \
    -v socket://192.168.1.42:9100 \
    -P /usr/share/cups/model/Ricoh-Aficio_SP_C240SF-rastertoddst.ppd
```

## Build a Debian package

On Zorin OS, Ubuntu or Debian:

```bash
sudo apt install devscripts debhelper
make deb
sudo apt install ../ricoh-spc240sf-driver_1.0.0-1_amd64.deb
```

The package installs the filter, PPD, USB rule and auto-registration helper.
Package upgrades preserve existing print queues; `apt purge` removes orphaned
driver queues.

## Performance

Measured on a 4-core x86_64 system with a synthetic A4 600 dpi CMYK page
(4960 × 7016 pixels, approximately 133 MB of raster data):

| Implementation | Wall time | CPU usage |
|---|---:|---:|
| Python reference | ~30 s | 100% |
| C, single-threaded | 0.79 s | 65% |
| C, multi-threaded | **0.17 s** | **290%** |

The C filter encodes the independent K, Y, M and C JBIG planes in parallel.
Set `RASTERTODDST_THREADS=0` in the job environment to force serial encoding
when diagnosing an encoder or threading problem.

## Reverse engineering and DDST documentation

The driver was reverse-engineered from the macOS
`RicohAficioSPC240SFFilter` binary and cross-checked against the Windows/macOS
drivers stored outside the published source tree. The SP C240SF uses `GDIJ`,
`GJET`, `GDIP` and `GDIB` headers around per-plane JBIG image data.

- [`DDST_FORMAT.md`](DDST_FORMAT.md) — Ricoh DDST wire-format documentation.
- [`ANALYSE_COMPATIBILITE.md`](ANALYSE_COMPATIBILITE.md) — compatibility
  diagnosis, firmware findings and physical validation.
- [`COMPARISON.md`](COMPARISON.md) — comparison with other open-source Ricoh
  monochrome drivers.

### Generate and validate a DDST stream

```bash
python3 make_test_raster.py > /tmp/page.raster
./rastertoddst 1 user "title" 1 "PageSize=A4 ColorModel=RGB" \
    /tmp/page.raster > /tmp/out.ddst
python3 parse_ddst.py /tmp/out.ddst
```

Expected stream order:

```text
GDIJ → GJET → GDIP → GDIB (K, Y, M, C) → JIDG
```

## Project structure

| File | Purpose |
|---|---|
| [`rastertoddst.c`](rastertoddst.c) | Production multi-threaded native CUPS filter. |
| [`rastertoddst.py`](rastertoddst.py) | Readable Python reference implementation. |
| [`Ricoh-Aficio_SP_C240SF-rastertoddst.ppd`](Ricoh-Aficio_SP_C240SF-rastertoddst.ppd) | Printer options and CUPS filter declaration. |
| [`install.sh`](install.sh) | One-command build, installation, USB detection and queue setup. |
| [`install-usb.sh`](install-usb.sh) | Compatibility wrapper for USB installation. |
| [`parse_ddst.py`](parse_ddst.py) | Strict DDST stream parser and validator. |
| [`make_test_raster.py`](make_test_raster.py) | Synthetic CUPS raster generator. |
| [`debian/`](debian/) | Debian packaging, udev rule and USB auto-registration helper. |

## Known limitations

- Odd-page duplex jobs do not yet insert the vendor driver's synthetic blank
  partner page.
- The Bayer 8×8 halftone is functional but may not match the proprietary
  Windows colour screens exactly.
- Only A4 USB printing has completed physical validation so far.
- Scanning support for the MFP is not part of the working printer driver.

Contributions, hardware test reports and captured DDST streams are welcome.
Please include the Linux distribution, connection type, paper size, colour
mode and duplex setting when reporting a result.

## License

Licensed under **GPL-2.0-or-later**. See [`LICENSE`](LICENSE).

---

**Search keywords:** Ricoh Aficio SP C240SF Linux driver · Ricoh SP C240SF
Ubuntu driver · Ricoh SPC240SF Debian driver · pilote Ricoh SP C240SF Linux ·
pilote imprimante Ricoh Zorin OS · Ricoh CUPS DDST driver · Ricoh rastertoddst ·
Ricoh SP C240SF USB colour duplex printing
