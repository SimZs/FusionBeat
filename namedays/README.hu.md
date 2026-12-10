# FusionBeat-névnaptárak

[English](README.md) · Magyar

A mappában található hat JSON-fájl közvetlenül feltölthető a rádióra. Saját névnaptár készítéséhez másolj le egy meglévő fájlt, például a [magyar névnaptárat](fusionbeat_namedays_hu.json). Adj a másolatnak új fájlnevet, és nyisd meg UTF-8-at támogató szövegszerkesztővel.

| Mező | Mit adj meg? |
| --- | --- |
| `schema` | Hagyd meg az `1` számértéket. |
| `code` | A naptár rövid, állandó nyelvi kódja, például `hu`. |
| `name` | A naptár neve, ahogyan a rádión meg szeretnéd jeleníteni. |
| `days` | Pontosan 366 szöveges bejegyzés, január 1-jétől december 31-ig, dátum szerinti sorrendben. |

Február 29. helye minden évben a **60. bejegyzés**, február 28. és március 1. között. Ha egy napra több név jut, egyetlen szövegen belül, vesszővel válaszd el őket, például `"Alpár,Fruzsina,Bazil"`. Ha egy naphoz nem tartozik név, írj üres szöveget (`""`), így a következő napok a helyükön maradnak. Mentsd a fájlt UTF-8 kódolású JSON-ként. A fájl mérete legfeljebb 32 KiB lehet.

A rádió webes felületén nyisd meg a **Beállítások → További funkciók → Névnap** részt. Kattints a **Naptár importálása** gombra, válaszd ki a JSON-fájlt, majd igény szerint kapcsold be a **Megjelenítés** opciót. Sikeres feltöltéskor az új naptár azonnal felváltja a korábbit. A rádió egyszerre egy naptárat tárol.
