# A Station Manager használata

[English](stationmanager_readme.md) · [Vissza a bemutatóhoz](../README.hu.md) · [Telepítési útmutató](../docs/INSTALL.hu.md)

<p align="center"><a href="../docs/images/stationmanager.png"><img src="../docs/images/stationmanager.png" alt="A Station Manager főablaka a lejátszási listával és a logókereső gombokkal" width="599"></a></p>

1. A **Radio IP** mezőbe írd be a rádió IP-címét.
2. A **Read from radio** gombbal olvasd be a rádió lejátszási listáját. A beolvasás alatt a lejátszás szünetel.
3. Korábban mentett lista megnyitásához válaszd az **Open list** gombot. A **Merge** gombbal több listát fűzhetsz össze.
4. A **Logo options** részen állíthatod be a feltöltendő állomáslogók méretét, minőségét és színmélységét. A jobb oldali **LOGO** menüben a **Find all missing** az összes hiányzó logót megkeresi. A **Find selected** a kijelölt állomásokhoz keres logót.
5. Az állomáslistát a lista alatti gombokkal szerkesztheted. Új állomáshoz kattints az **Add** gombra. A **Radio Browser search** lapon az internetes rádióadók között kereshetsz, a **Manual URL** lapon pedig közvetlenül megadhatod az adás URL-jét.

<p align="center"><a href="../docs/images/stationmanager_add.png"><img src="../docs/images/stationmanager_add.png" alt="Állomás hozzáadása a Radio Browser keresőjével vagy az adás URL-jével" width="516"></a></p>

## META ID / URL

Kattints duplán az állomás **META ID / URL** cellájára. Új állomás felvételekor a **Manual URL** lapon is megtalálod ezt a mezőt.

| A mező tartalma | Honnan érkezik az előadó és a dalcím? |
| --- | --- |
| Üres | Az adásba ágyazott metaadatokból |
| 1–9 számjegy, például `198` | A MyOnlineRadio adatbázisából |
| Icecast státuszcím, például `https://example.org/status-json.xsl?mount=/live` | A megadott szerver JSON-válaszából, körülbelül 20 másodpercenként frissítve |

A **Link** mezőben maradjon a hallgatni kívánt adás címe. A **META ID / URL** mezőbe legfeljebb 255 ASCII karakterből álló HTTP- vagy HTTPS-címet írj. A szóközöket `%20` formában add meg. A cím ne tartalmazzon bejelentkezési adatokat vagy `#` utáni részt.

A Station Manager és a WebUI **Playlist editor** ugyanazt az ötödik oszlopot használja a tabulátorokkal tagolt FusionBeat V3 CSV-fájlban. Az URL importáláskor, mentéskor és biztonsági másolat készítésekor is megmarad. URL-eket tartalmazó listához legalább a Station Manager 0.5-ös verzióját használd, mert a régebbi verziók törölhetik a címeket.

### Melyik forrást válaszd?

Az alábbi sorrend ajánlás. A rádió a **META ID / URL** mező beállítását követi, és nem vált automatikusan másik forrásra.

1. **Az adásba ágyazott metaadatok (ICY vagy Ogg).** Először hagyd üresen a mezőt. Ha az előadó és a dalcím számváltáskor helyesen frissül, nincs további teendőd. Az adatok a hanggal együtt érkeznek, így nincs szükség külön hálózati kérésre.
2. **Icecast META URL.** Ha a dalcím hiányzik vagy nem frissül, próbáld ki a [META Manager](#meta-manager) keresőt. A rádió körülbelül 20 másodpercenként kérdezi le a státuszoldalt. Ha a szerver csak a kiválasztott adás adatait küldi vissza, a válasz általában jóval kisebb a MyOnlineRadio teljes listájánál.
3. **MyOnlineRadio ID.** Ha nincs megbízható Icecast-forrás, add meg az állomás számos azonosítóját. A rádió körülbelül 15 másodpercenként letölti több állomás aktuális dalcímeit, majd az azonosító alapján kikeresi a megfelelő adást. Ez általában nagyobb adatforgalommal jár.

## META Manager

A Station Manager 0.7-ben megnézheted, hogy maga az adás küld-e dalcímet, és kereshetsz másik forrást is. A vizsgálatot a számítógép végzi. **A már kitöltött META ID-k és URL-ek védettek.** Ezeknél az állomásoknál is láthatod az adás saját dalcímét, de a program kihagyja őket a külső források keresésekor.

### A vizsgálat indítása

A **META Manager** menüben először válaszd ki, hányszor ellenőrizze a program az adást. A **One sample** egy gyors mintát vesz. Ha arra gyanakszol, hogy a dalcím beragadt, válaszd a **Check again after 3 minutes** vagy a **Check again after 5 minutes** lehetőséget.

Ezután indítsd el az **Analyse selected stations** parancsot a kijelölt állomásokhoz, vagy az **Analyse entire playlist** parancsot a teljes listához.

1. A program közvetlenül az adásból olvassa ki az ICY-adatokat vagy az Ogg FLAC és Ogg Vorbis címkéket.
2. Ha ismétlést kértél, az első kör után kivárja a választott időt, majd összehasonlítja a két mintát.
3. Ha a META mező üres, és a cím változását nem sikerült igazolni, a program az adás szerverén keres Icecast-státuszoldalt.
4. Ha nincs közvetlen találat, a program állomásnév alapján legfeljebb három másik adásváltozatot ellenőriz a Radio Browser katalógusából. Így akár egy másik szerveren futó MP3-adás is segíthet a FLAC-adás dalcímének megtalálásában.

### Az eredmények értelmezése

| Állapot | Mit jelent? |
| --- | --- |
| **Verified** | Két különböző, dalcímnek tűnő szöveg érkezett. Azt még érdemes meghallgatással ellenőrizni, hogy a cím illik-e az adáshoz. |
| **Unverified** | Csak egy értékelhető cím érkezett, vagy a cím nem változott. Lehet, hogy még ugyanaz a szám szól. |
| **Suspicious** | A szöveg állomásnévnek, reklámnak vagy hiányos dalcímnek tűnik. |
| **Missing** | A program a mintában nem talált dalcímet. |
| **Offline** | A program nem tudott mintát venni. Próbáld újra később. |

Ha az adás saját dalcíme megfelelő, hagyd üresen a META mezőt. A **Protected** jelölés azt mutatja, hogy már van mentett ID vagy URL. Ezt csak kézzel módosíthatod.

### Find META URL

Ha csak az Icecast-státuszoldalakat szeretnéd ellenőrizni, válaszd a **META Manager → Quick Find META URL (Icecast only)** menüben a **Selected stations** vagy az **Entire playlist** lehetőséget.

Mindkét keresésnél az **Exact** az adott adáshoz tartozó forrást jelöli. Az **Alternative** másik adásból veszi a címet. Kiválasztás előtt hasonlítsd össze a műsort és a kijelzett dalcímet. A **Stream only** sorban van dalcím, de nincs a rádió számára használható Icecast URL. Ez a sor csak tájékoztatásra szolgál.

1. Dupla kattintással vagy a szóközbillentyűvel válassz állomásonként egy forrást. A **Select exact matches** egyszerre kijelöli a közvetlen találatokat. A **Clear selection** törli a kijelölést.
2. Az **Apply** csak a helyi lista üres META mezőit tölti ki. Az **Undo** egy lépésben visszavonja a módosításokat.
3. A **Save list** fájlba menti a listát a számítógépen. A **Write to radio** átküldi a rádióra.

A Station Manager eredeti ötletgazdája és fejlesztője **Scott Barber**.
