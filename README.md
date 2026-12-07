# SineForma Mastering

Suite de mastering : DUNE → DELTA COMP → PAYSAGE dans un seul plugin (VST3, AU, app autonome).
SineForma Convert reste une application à part.

## Ce qui vient d'où (7 déc. 2026)

| Module | Source copiée | Version |
|---|---|---|
| DUNE | `~/DuneBuild`, branche `options-max` | d25294b (7 déc.) |
| DELTA COMP | `~/dc-src/delta-comp-fix`, branche `filtres-dune` | 1faa368 (7 déc.) |
| PAYSAGE | `~/PaysageBuild`, `main` | 3e6c7bf (7 déc.) |

Les moteurs audio sont copiés tels quels. Seuls changements dans `modules/` :
- `createPluginFilter()` de chaque module masqué par `SINEFORMA_SUITE` ;
- interface de Paysage dans la suite : bouton Nagra de Dune, boutons carrés, Helvetica (sous `#ifdef SINEFORMA_SUITE`).

Les en-têtes communs à Dune et Paysage (identiques) sont dans `shared/`.

## Ce que la suite ajoute (`Source/`)

- ordre de la chaîne (6 ordres), changé entre deux blocs sous un fondu de 10 ms ;
- bypass par module, qui garde la latence du module (fondu de 20 ms) ;
- latence totale = somme des trois, annoncée à l'hôte ;
- les 274 paramètres des modules exposés à l'hôte (préfixes `du_`, `dc_`, `pa_`), automation et gestes compris ;
- barre SineForma : chaîne, leviers de bypass, ordre, latence, crêtes entrée/sortie.

## Construire

```bash
cd ~/dc-src/sineforma-suite
PATH=~/dc-tools/bin:$PATH /Users/dc24/cmake/CMake.app/Contents/bin/cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJUCE_DIR=$HOME/DuneBuild/build-options/_deps/juce-src
PATH=~/dc-tools/bin:$PATH /Users/dc24/cmake/CMake.app/Contents/bin/cmake --build build -j10
```

Produits : `build/SineFormaMastering_artefacts/Release/{VST3,AU,Standalone}`. Rien n'est installé automatiquement.

## Tests

- `build/suite_tests_artefacts/Release/suite_tests` : suite = les trois plugins en série (44,1 et 96 kHz), bypass, paramètres transmis, état, ordre. Dernier résultat : `tests/last_run.txt`.
- `build/vst3_check_artefacts/Release/vst3_check "<chemin du .vst3>"` : chargement comme dans une station. Dernier résultat : `tests/vst3_check_last.txt`.
- `build/suite_snap_artefacts/Release/suite_snap <dossier>` : images de l'interface.
