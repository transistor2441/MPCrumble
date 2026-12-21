# MPCrumble v1.0

Générateur de rumble techno pour MPC, en **effet d'insert** sur la piste du kick. Il détecte les kicks, suit leur hauteur, et construit un rumble à partir de 4 slots en parallèle (11 modules), ducké sous chaque kick, mono dans le grave, limité. Le kick passe intact (niveau `Kick`). Inspiré des possibilités de Rumble Forge (Kreuzberg Audio), écrit de zéro.

16 presets se changent **en live** : avec le paramètre `Preset` (écran, Q-Link, automation) ou en MIDI (notes, CC, Program Change) via l'instrument compagnon **MPCrumble Ctrl**, puisque la MPC n'envoie aucun MIDI aux effets.

## Dépôt et compilation

Ce dépôt se clone dans `plugins/MPCrumble` du [MPC Plugin SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk) (1.2). La racine est le projet de l'effet ; `ctrl/` est celui de MPCrumble Ctrl ; `tests/` contient le banc d'essai.

    python3 tools/build.py plugins/MPCrumble
    python3 tools/build.py plugins/MPCrumble/ctrl

Sorties : `plugins/MPCrumble/build/transistor2441 - VST - MPCrumble/` et `plugins/MPCrumble/ctrl/build/transistor2441 - VST - MPCrumble Ctrl/`.

## Installation

- MPC OS **3.10.1 ou plus** (Live III, Live II, Force, One, X, Key…).
- Sur la machine : Preferences → Enhancements (Beta) → **Enable Enhancements** et **External Plugin Support**.
- Copier le dossier `transistor2441 - VST - MPCrumble/` (et `transistor2441 - VST - MPCrumble Ctrl/` si besoin) dans `VST2 Plugins/` à la racine d'une clé ou d'une carte SD.
- Sur la piste du kick : Insert → External Plugins → MPCrumble.
- MPC Sample : l'effet y tourne en Knob FX (firmware 1.4.0+, MIDI Config → Dev Enhancements (Beta) → Custom Plug-In Support). Les knobs donnent Preset, Rumble et 1 Time ; avec SHIFT, Duck, 1 Tone et Drive. MPCrumble Ctrl, qui est un instrument, ne tourne pas sur la MPC Sample.

## Changer de preset en live

| Source | Comment |
|---|---|
| Écran / Q-Link | Knob `Preset` (page MAIN). |
| Automation | Le paramètre `Preset` s'automatise dans la séquence, comme n'importe quel paramètre d'insert. |
| MIDI | MPCrumble Ctrl sur une piste MIDI qui reçoit les messages (séquence ou contrôleur externe) : notes C1…D#2 → presets 1…16 (les 16 pads), E2 = précédent, F2 = suivant ; Program Change n → preset n+1 ; un CC (102 par défaut, en zones ou en valeur). Canal Omni ou 1–16. |

`Change At` cale le changement : **Now**, au prochain **Kick** (par défaut : le rumble est ducké à ce moment-là, donc le changement est inaudible), au prochain **Beat** ou à la prochaine **Bar**. Sans transport, Beat et Bar changent tout de suite ; en mode Kick, le changement se fait au bout de 2 s si aucun kick n'arrive.

`Link` (A–D) : chaque instance de MPCrumble suit un link ; MPCrumble Ctrl envoie sur un link ou sur **All**. Plusieurs pistes de kick peuvent donc être pilotées ensemble ou séparément.

Un rappel de preset ne touche qu'au son. Output, Kick, Solo, Sens, Tune/Note, Change At et Link restent comme ils sont.

**STORE** écrit le réglage courant dans le preset courant. La table des 16 presets est sauvegardée avec le projet. Les noms restent ceux d'usine en v1.

## Pages

- **MAIN** : Preset, Change At, Link, Store · Rumble, Kick, Output, Solo · Sens, Tune (Auto/Manual), Note, Pitch · Pump, Swell, Ceiling.
- **SLOT 1-2 / SLOT 3-4** : par slot, Module, Level, Tone (passe-bas de sortie), Char, Time, Offbeat (retard jusqu'à ½ temps), Groove (pompe au tempo).
- **DUCK** : source (Off, Kick, 1/4, 1/8, 1/16, 1/8T, 1/16T), Depth, Hold, Release, Curve (Exp, Lin, Log, S), Swing, Phase. Les sources de grille suivent le transport ; à l'arrêt, c'est le kick qui déclenche.
- **MASTER** : Bass Mono (LR4, Off–250 Hz), Sub Cut, Tilt, Width, Drive, Glue.

## Modules

| Module | Ce qu'il fait | Char | Time |
|---|---|---|---|
| VERB | Le rumble classique : kick saturé → réverbe FDN sombre à 8 lignes → saturé | drive et brillance | décroissance 0,25–5 s |
| SOG | La queue de réverbe gonfle jusqu'au temps suivant, coupée par le kick | courbe | longueur 1/16–2 temps |
| PULS | Écho rythmique, feedback saturé et filtré en bande | drive / feedback | division 1/16…3/8 |
| FUND | Sinus sur la fondamentale du kick, qui décroît | saturation | décroissance |
| PULL | Sub qui monte du silence et arrive sur la grille | courbe | longueur 1/16…2 mesures |
| BEAT | Deux voix désaccordées qui battent ; au-delà de 60 %, Reese | désaccord / Reese | décroissance |
| DRONE | FM 2 opérateurs accordée sur le kick, avec feedback | index | décroissance (100 % = tenue) |
| KESSEL | 3 boucles d'écho accordées et saturées ; au-delà de 100 %, auto-oscillation (sécurité après 4 s sans kick) | saturation | feedback 50–110 % |
| WALZE | Redresseur, wavefolder et octave basse sur le corps du kick prolongé | pli | décroissance |
| DRIFT | Décalage de fréquence BLU (Hilbert) avec feedback au 1/16 : le rumble glisse | décalage 0,5–25 Hz | feedback |
| GRAIN | Gèle 150 ms de kick et les rejoue en nuage de 8 grains stéréo | dispersion de hauteur et de stéréo | taille de grain 25–150 ms |

L'accord suit la hauteur du kick, mesurée entre 60 et 200 ms après chaque frappe. Les modules accordés utilisent la mesure du kick précédent. En mode Manual, c'est `Note` qui fait foi. `Pitch` transpose les deux.

## Mesures (banc d'essai, kick synthétique à 128 BPM)

- Détection : 32/32 kicks de 42 à 65 Hz, à 0 dB comme à −16 dB, sans fausse détection avec des charleys forts sur les contretemps, et 32/32 avec des kicks à la croche.
- Hauteur suivie à ±0,5 Hz (42,5 / 50,3 / 58,1 / 65,1 Hz pour 42 / 50 / 58 / 65).
- Les 11 modules sortent entre −10,6 et −13,8 dB RMS en solo (niveaux équilibrés).
- host_sim du SDK : 20 PASS, 0 avertissement, 0 échec.
- CPU sur desktop : 0,23 % du temps réel sans slot, 0,4–0,8 % pour les presets, 0,5–1 % avec 4 slots du même module. Le SDK estime le facteur pour un Cortex-A17 (Live II, Force, One) à ×15–25, soit environ 6–19 % d'un cœur pour les presets. Ces chiffres **restent à confirmer sur la machine**. La Live III a un CPU 64 bits nettement plus rapide.

## Limites connues (v1)

- Pas de « look-ahead » sur le limiteur (aucune latence ajoutée) : attaque instantanée, puis un écrêtage dur au plafond par sécurité.
- Le texte de Time/Char dépend du module. Après un changement de module, il se met à jour au prochain toucher du contrôle.
- Les noms des presets ne se renomment pas encore. STORE écrase un preset d'usine (la valeur d'usine reste dans le code).
- Pas d'entrée sidechain externe : la MPC ne donne que 2 entrées à un effet.
- Le changement de preset déclenché par MPCrumble Ctrl a été testé entre deux bibliothèques chargées séparément sur Linux, mais **pas encore sur une MPC**.

## Fichiers

- `src/MPCrumble.cpp` : paramètres, presets, changement en live, duck, pump, master, limiteur.
- `src/rumble_dsp.h` : détecteur de kick et de hauteur, FDN, Hilbert, les 11 modules.
- `src/rumble_bus.h` : le lien avec MPCrumble Ctrl (copie identique dans les deux projets).

Licence MIT. Tout le DSP est original ; les coefficients du transformateur de Hilbert sont ceux, publics, d'Olli Niemitalo.
