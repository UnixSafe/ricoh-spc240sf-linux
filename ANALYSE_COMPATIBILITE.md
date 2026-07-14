# Analyse de compatibilite — Ricoh Aficio SP C240SF

## Conclusion

Le flux DDST doit etre valide par le micrologiciel, pas seulement par le
parseur local. Le reverse engineering dynamique/statique du filtre macOS a
confirme plusieurs contraintes susceptibles de faire rejeter tout le travail :

* l'ordre initial est `GDIJ`, puis `GJET` (et non l'inverse) ;
* `GDIJ+0x14` contient une date/heure locale empaquetee (`destinyDate`), pas
  le PID du processus ;
* `GDIJ+0x38` contient le titre/nom du document, pas le hostname ;
* `GJET+0x98` est un code comptable Ricoh `UserCode`, vide par defaut, pas le
  login Unix/CUPS ;
* apres le BIH JBIG de 20 octets, le BID de chaque plan doit etre complete par
  des zeros jusqu'a un multiple de 32 octets.
* la largeur de trame 1 bit est arrondie a un multiple de 128 pixels ;
* `GDIP+0x38/+0x3c` contient les dimensions physiques du papier en micrometres,
  pas les dimensions PostScript en points.

Le champ `GDIJ+0x0A` reste le nombre de copies, pas la hauteur de la page.

La correction qui forcait le BIH JBIG a `0x48` n'est pas retenue. Le pilote
macOS de reference appelle `ImxJBIGEncoderInit` avec le mode `1`; ce chemin
produit `0x40` (`JBG_LRLTWO`). L'option `0x48` est reservee a l'autre branche
de l'encodeur. Le filtre Linux emet donc `order=0x03`, `options=0x40`.

## Corrections appliquees

| Zone | Probleme | Correction |
|---|---|---|
| Ordre du flux | Le filtre Linux envoyait `GJET` avant `GDIJ`. | Emettre `GDIJ` (120 octets), puis `GJET` (168 octets), avant le premier `GDIP`. |
| `GDIJ+0x0A` | La hauteur raster etait envoyee comme nombre de copies. Une page de 240 lignes annoncait 240 copies. | Ecriture de `cups_page_header2_t.NumCopies` (ou 1 si nul). |
| `GDIJ+0x14` | Le PID etait place dans un champ qui n'est pas un identifiant de processus. | Ecriture de la date/heure locale au format `destinyDate` confirme dans le pilote macOS. |
| `GDIJ+0x38` | Le hostname etait ecrit dans le champ nom de fichier. | Ecriture du titre/nom du document fourni par CUPS. |
| `GJET+0x98` | Le login Unix/CUPS etait utilise comme code comptable. | `UserCode` explicite seulement, vide par defaut. |
| JBIG BIH | `0x48` diverge du chemin `djz_Compress` du pilote macOS fourni. | `0x40` conserve dans `jbg_enc_options`. |
| JBIG BID | La taille encodee pouvait ne pas respecter l'alignement attendu par le firmware. | Apres le BIH de 20 octets, padding zero du BID a un multiple de 32 octets; la taille `GDIB` inclut le padding. |
| Largeur de trame | La largeur etait arrondie a 32 pixels seulement. | Comme le pilote macOS, arrondi de `ditherBitWidth` a 128 bits, soit 128 pixels a 1 bpp. |
| `GDIP+0x38/+0x3c` | Le filtre envoyait environ `595x842` (points) pour une feuille A4. | Conversion de `PageSize` en micrometres, soit environ `210000x297000`. |
| Analyse du flux | Le parseur affichait ce champ comme `bitHeight`. | Il affiche maintenant `copies`. |
| Detection USB | Le helper udev abandonnait apres 5 s, alors que CUPS peut enumerer plus tard et udev ne relance pas necessairement le meme evenement. | Attente portee a 30 s et message systeme explicite. L'installateur detecte aussi directement une imprimante deja connectee et cree ou rafraichit la file sans attendre udev. |

## CUPS et pilote natif sous Zorin OS

Le chemin natif d'impression Linux/Zorin reste CUPS : l'application produit
un travail, CUPS le convertit en raster, `rastertoddst` genere le protocole
proprietaire, puis le backend CUPS transporte les octets par USB ou reseau.
Il n'est pas necessaire d'ecrire un pilote noyau USB specifique.

Un envoi `lp -o raw` sert uniquement a diagnostiquer le protocole : le fichier
DDST deja genere est alors transmis tel quel, sans conversion ni second appel
du filtre. CUPS reste utilise comme transport, mais ses filtres sont contournes.

## Ce qui peut encore empecher une impression

1. **File CUPS non creee ou mauvaise URI.** Le filtre ne sera jamais appele.
   Verifier `lpstat -v -p RicohSPC240SF` et `lpinfo -v | grep -i ricoh`.
   Pour USB, preferer `sudo ./install-usb.sh`; pour le reseau, fournir une URI
   explicite, par exemple `sudo ./install.sh socket://IP:9100`.
2. **Filtre non lance ou raster non pris en charge.** Le journal doit contenir
   soit `rastertoddst`, soit un message `unsupported color space`. Activer le
   log CUPS avant le test : `sudo cupsctl --debug-logging`, puis consulter
   `sudo tail -f /var/log/cups/error_log`.
3. **Compatibilite firmware restante.** Les flux A4 monochrome, couleur CMYK et
   recto verso bord long sur deux pages ont ete acceptes par l'imprimante
   physique le 2026-07-14. Les formats, bacs et cas recto verso impairs non
   testes restent a valider sur le materiel.
4. **Qualite couleur.** Le Bayer 8x8 est une approximation des ecrans
   proprietaires Windows. Cela peut degrader le rendu, mais n'est pas une
   cause etablie de rejet du travail par l'imprimante.
5. **Duplex encore experimental.** Le filtre reproduit maintenant l'ordre Mac
   (deuxieme page puis premiere), les indices de face zero-based et la rotation
   de 180 degres du verso en bord long. Il ne synthetise pas encore la face
   blanche requise quand le nombre de pages est impair.

## Verification sans imprimante

```sh
make clean all
python3 make_test_raster.py > /tmp/spc240sf.raster
./rastertoddst 1 user test 1 'PageSize=A4 ColorModel=RGB' \
    /tmp/spc240sf.raster > /tmp/spc240sf.ddst
python3 parse_ddst.py /tmp/spc240sf.ddst
```

Verifier dans la sortie : les en-tetes commencent exactement par `GDIJ`, puis
`GJET`, suivis de `GDIP`, `GDIB`, puis `JIDG`; `GDIJ` doit afficher `copies=1`.
Le premier BIH JBIG doit contenir `order=0x03`, `options=0x40`. Pour chaque
plan non vide, `(taille_plan - 20) % 32` doit valoir zero.

## Verification sur la machine cible

```sh
sudo ./install-usb.sh
lpstat -v -p RicohSPC240SF
sudo cupsctl --debug-logging
lp -d RicohSPC240SF /usr/share/cups/data/testprint
sudo tail -n 200 /var/log/cups/error_log
```

Pour isoler le transport du filtrage, on peut aussi envoyer un fichier DDST
prealablement genere et valide :

```sh
lp -d RicohSPC240SF -o raw /tmp/spc240sf.ddst
```

Ne jamais appliquer `-o raw` a un PDF, PostScript ou raster CUPS : dans ce
mode, l'imprimante attend directement le flux DDST.

Les impressions physiques A4 monochrome, couleur et recto verso bord long ont
ete observees avec succes le 2026-07-14. Les autres formats, bacs et documents
recto verso comportant un nombre impair de pages restent a valider.
