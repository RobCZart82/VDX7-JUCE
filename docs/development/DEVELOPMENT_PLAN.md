# VDX7 egységes fejlesztési terv / Current development plan

Frissítve / Updated: 2026-12-23. Egyetlen irányadó aktív terv / Sole active plan.

**Publikálás TELJESÜLT:** a v1.2.0 megjelent; részletek alább.

## Aktuális kiadási állapot / Current release status

**Publikálás TELJESÜLT:** [v1.2.0 stable Latest](https://github.com/RobCZart82/VDX7-JUCE/releases/tag/v1.2.0),
2026-10-14. Published source: `7e2271352d0f05fdad39bae26fdec764064fa1e1`;
package run: 38548177165. Four unchanged VST3 downloads; matching source inside
both Manual ZIPs. Documentation changes do not rebuild or replace releases.

Végleges csomagellenőrzés PASS, Windows/macOS teszt OWNER-REPORTED PASS,
kifejezett publikálási engedély. Nem közölt részletes műszeres teszt nem PASS.
Final packages verified; explicit owner-reported acceptance and authorization.
Unreported exhaustive measurements are not claimed PASS.

- [Final acceptance / Végleges elfogadás](../validation/FINAL_120_OWNER_ACCEPTANCE_20261014.md)
- [Download policy / Letöltések](../release/PUBLIC_DOWNLOADS.md)
- [English guide](../guides/GUIDE_EN.md) / [Magyar kézikönyv](../guides/GUIDE_HU.md)

## Karbantartás / Maintenance

1. **Dokumentációs audit mainben (#200).** Bilingual current navigation and
   UTF-8 consistency tests integrated. A dokumentációs javítás beolvadt.
2. **Csomagolási fail-fast javítás mainben (#201).** Single configure and
   executable failure regression integrated, not a new package-production run.
   A kiadott binárisokat nem módosítja.
3. **Tervrendezés mainben (#202).** Compact active plan and preserved historical
   ledger integrated in #202. A rövid aktív terv és teljes történeti napló
   beolvadt; nem függőben lévő rendezési feladat.
4. **CI/configure regression maintenance mainben (#203).** Added successful
   final/candidate configure-argument coverage and migrated five workflows from
   the retired macos-14 runner to macos-15. Local suite 118/118 PASS; review
   completed with no findings; PR Windows, macOS and sanitizer checks PASS.
   Post-merge main Windows and macOS builds also PASS at
   `dab5dc76e6077b4eb6ed91d765ccab6085177dbe`.
   Universal arm64/x86_64 and the macOS 11 deployment target remain unchanged.
   Ez CI/teszt-karbantartás; nem új csomagolás vagy release.

5. **Dokumentációs pontosítás mainben (#205).** A két kézikönyv a végleges
   v1.2.0 tesztadatokat közli. Both guides reflect final v1.2.0 acceptance.

6. **ROM útmutatás / ROM guidance ([#207](https://github.com/RobCZart82/VDX7-JUCE/issues/207)).**
   A fájlválasztó és a betöltési hibák jelzik a támogatott v1.8 verziót.
   A betöltési feltételek változatlanok. The chooser and error messages
   identify the supported firmware. Added bank-size and recovery guidance
   assertions. Manual host verification pending.

## Stabilitási ellenőrzés / Stability validation

A v1.2.1 egy lehetséges javítókiadás. A kiadásról reprodukált hibák és
ellenőrzött javítások alapján döntünk. A felület, a Classic/Clean hangkarakter
és a meglévő projektek kompatibilitása a vizsgálat alapja.

v1.2.1 is a possible maintenance release. A release decision depends on
reproduced defects and verified fixes. Preserve the UI, Classic/Clean sound
character and compatibility with existing projects.

| Sorrend / Order | Próba / Scenario | Elvárt eredmény / Expected result |
| --- | --- | --- |
| 1 | Külön REAPER tesztprojekt v1.2.0 VST3-mal, két példánnyal, Classic és Clean móddal, módosított hangszínnel, importált bankkal és automatizálással. Mentés, a host teljes bezárása, újranyitás. / Save a disposable REAPER project with two v1.2.0 VST3 instances, Classic and Clean, an edited voice, imported bank and automation. Quit and reopen the host. | Mindkét példány megőrzi saját hangját, módját, bankját és automatizálását. / Each instance retains its sound, mode, bank and automation. |
| 2 | A tesztprojekt másolatában eltűnt importált bankfájl, illetve hiányzó, majd helyreállított eredeti v1.8 ROM. / In a copy, remove the test bank source and exercise missing-ROM recovery with original v1.8. | A mentett hang és bank megmarad, a megfelelő ROM betöltésével a projekt helyreáll. / The saved voice and bank survive, and the matching ROM restores the project. |
| 3 | Sustain, stop és újraindítás, ciklusugrás, valós idejű és offline render, végül többpéldányos hosszú futás. / Exercise sustain, stop and restart, loop jumps, real-time and offline rendering, then an extended run with multiple instances. | Nincs beragadt hang, ismételhető kimaradás vagy fagyás. / No stuck notes, reproducible dropouts or hangs. |

Állapot: a fenti hostpróbák ebben a körben még nem futottak. Hibánál rögzítsd
a build azonosítóját, a hostot, az operációs rendszert, a mintavételt, a
pufferméretet és a reprodukció lépéseit. Ismételd meg v1.2.0-val és az aktuális
main builddel. Igazolt javításhoz adj célzott regressziós esetet, majd ellenőrizd
a végleges csomagokat mindkét platformon a publikálási döntés előtt.

Status: the host scenarios above have yet to run in this round. For a failure,
record the build identity, host, OS, sample rate, buffer size and reproduction
steps. Repeat with published v1.2.0 and the current main build. Add a focused
regression case for a confirmed fix and validate the final packages on both
platforms before a publication decision.

## Állandó korlátok / Standing boundaries

- Original Yamaha DX7 Mk I v1.8 only; firmware not distributed.
  Kizárólag original v1.8 támogatott, ROM nem terjeszthető.
- Fresh main/head, relevant regression and CI, review, serial SHA-bound merge,
  then separate green main checks. No admin merge or force push.
- Preserve others' work, 148 parameter IDs/order, project compatibility and RT
  boundaries. No automatic plugin installation or DAW-project modification.
- Future publication requires explicit authority; no release/tag/asset replacement.

## Történet / History

[Complete preserved ledger / Teljes megőrzött napló](../archive/DEVELOPMENT_PLAN_HISTORY_20261014.md).
Old dates, SHA-bound PASS/NOT RUN and D/T/M identifiers remain searchable there,
not a competing roadmap. A történeti állítások nem írják felül a kiadást vagy
ezt az aktív tervet; újraaktiválásuk friss ellenőrzést igényel.
