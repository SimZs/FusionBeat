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
2. **Icecast META URL.** Ha a dalcím hiányzik vagy nem frissül, próbáld ki a [Find META URL](#find-meta-url) keresőt. A rádió körülbelül 20 másodpercenként kérdezi le a státuszoldalt. Ha a szerver csak a kiválasztott adás adatait küldi vissza, a válasz általában jóval kisebb a MyOnlineRadio teljes listájánál.
3. **MyOnlineRadio ID.** Ha nincs megbízható Icecast-forrás, add meg az állomás számos azonosítóját. A rádió körülbelül 15 másodpercenként letölti több állomás aktuális dalcímeit, majd az azonosító alapján kikeresi a megfelelő adást. Ez általában nagyobb adatforgalommal jár.

## Find META URL

A Station Manager 0.6-os verziójától a számítógép megkeresi a nyilvános Icecast státuszoldalakat. A keresés csak az üres META mezőket vizsgálja. A meglévő azonosítókat és URL-eket az **Apply** sem írja felül.

1. Jelöld ki a keresendő állomásokat, majd válaszd a **Find META URL → Selected stations** menüpontot. A teljes listához válaszd a **Find META URL → Entire playlist** lehetőséget.
2. Nézd meg a **Now playing** oszlopot. Az **Exact** találat a hallgatott adáshoz tartozik. Az **Alternative** ugyanazon a szerveren egy másik adásváltozatot jelöl, amely akár más műsort is sugározhat. Ha például a FLAC-adásból hiányzik a dalcím, ellenőrizd, hogy az MP3-változatban ugyanaz a szám szól-e.
3. Dupla kattintással vagy a szóközbillentyűvel jelölj ki állomásonként egy forrást. A **Select exact matches** egyszerre kijelöli a pontos egyezéseket. A **Clear selection** törli a kijelölést.
4. Az **Apply** a helyi listát módosítja. Az **Undo** egy lépésben visszavonja a módosításokat. A **Save list** fájlba menti a listát, a **Write to radio** pedig elküldi a rádióra.

Ha nincs találat, előfordulhat, hogy a szerver nem tesz közzé státuszoldalt, vagy éppen nem küld dalcímet. Ilyenkor a mező üres marad.

A StationManager eredeti megálmodója és megalkotója: **Scott Barber**
