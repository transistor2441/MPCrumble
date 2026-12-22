# MPCrumble v1.5

Générateur de rumble techno pour MPC, en **effet d'insert** sur la piste du kick. Il détecte les kicks, suit leur hauteur, et construit un rumble à partir de 4 slots en parallèle (15 modules), ducké sous chaque kick, mono dans le grave, limité. Le kick passe intact (niveau `Kick`). Inspiré des possibilités de Rumble Forge (Kreuzberg Audio), écrit de zéro.

Les 16 slots de la banque live se changent **en live** : avec le paramètre `Slot` (écran, Q-Link, automation) ou en MIDI (notes, CC, Program Change) via l'instrument compagnon **MPCrumble Ctrl**, puisque la MPC n'envoie aucun MIDI aux effets.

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
- MPC Sample : l'effet y tourne en Knob FX (firmware 1.4.0+, MIDI Config → Dev Enhancements (Beta) → Custom Plug-In Support). Les knobs donnent Slot, Rumble et 1 Time ; avec SHIFT, Duck, 1 Tone et Drive. MPCrumble Ctrl, qui est un instrument, ne tourne pas sur la MPC Sample.

## Changer de preset en live

| Source | Comment |
|---|---|
| Écran / Q-Link | Knob `Slot` (page MAIN). |
| Automation | Le paramètre `Slot` s'automatise dans la séquence, comme n'importe quel paramètre d'insert. |
| MIDI | MPCrumble Ctrl sur une piste MIDI qui reçoit les messages (séquence ou contrôleur externe) : notes C1…D#2 → presets 1…16 (les 16 pads), E2 = précédent, F2 = suivant ; Program Change n → preset n+1 ; un CC (102 par défaut, en zones ou en valeur). Canal Omni ou 1–16. |

`Change At` cale le changement : **Now**, au prochain **Kick** (par défaut : le rumble est ducké à ce moment-là, donc le changement est inaudible), au prochain **Beat** ou à la prochaine **Bar**. Sans transport, Beat et Bar changent tout de suite ; en mode Kick, le changement se fait au bout de 2 s si aucun kick n'arrive.

`Link` (A–D) : chaque instance de MPCrumble suit un link ; MPCrumble Ctrl envoie sur un link ou sur **All**. Plusieurs pistes de kick peuvent donc être pilotées ensemble ou séparément.

Un rappel de preset ne touche qu'au son. Output, Kick, Solo, Sens, Tune/Note, Change At et Link restent comme ils sont.

### Choisir et sauvegarder des sons

**56 sons d'usine**, classés par usage en 7 catégories : **Driving** (peak time), **Deep** (dub, profond), **Hypnotic** (boucles, échos, glissements), **Industrial** (saturé, broyé), **Groove** (pompe, swing, gates), **Bassline** (lignes ROLL accordées), **Texture** (grains, drones). On y accède de deux façons :

- **Le menu de presets de la MPC** (barre du haut du plugin) : la liste complète, rangée par catégorie et nommée « Catégorie: Nom ». Choisir un son ne touche ni à Output, Kick, Solo, Link, Change At, ni au slot.
- **Le knob Sound** (page MAIN) : la même liste sur l'écran tactile, ou sur une Q-Link. Le son arrive au moment réglé par Change At.

**La banque live** : ce sont les 16 slots que pilotent le knob **Slot**, MPCrumble Ctrl et l'automation.
- **STORE** range le son courant dans le slot affiché par Slot.
- **RESTORE** remet le son d'usine du slot.
- La banque est sauvegardée avec le projet, et dans tout preset utilisateur enregistré depuis le menu de presets de la MPC.

Pour monter un set : choisis un son avec Sound, ajuste-le, choisis un slot avec Slot, puis STORE. Recommence pour chaque slot, puis pilote les 16 slots en MIDI.

Charger un preset utilisateur qui contient une banque modifiée remplace la banque ; un son d'usine ne la touche jamais.

## Pages

- **MAIN** : Sound, Slot, Change At, Link · Rumble, Kick, Output (même plage −inf…+12 dB pour les trois), Solo · Sens, Tune (Auto/Manual), Note, Pitch · Pump, Swell, Store, Restore.
- **SLOT 1-2 / SLOT 3-4** : par slot, Module, Level, Tone (passe-bas de sortie), Char, Time, Offbeat (retard jusqu'à ½ temps), Groove (pompe au tempo).
- **DUCK** : source (Off, Kick, 1/4, 1/8, 1/16, 1/8T, 1/16T), Depth, Hold, Release, Curve (Exp, Lin, Log, S), Swing, Phase. Les sources de grille suivent le transport ; à l'arrêt, c'est le kick qui déclenche.
- **MASTER** : Bass Mono (LR4, Off–250 Hz), Sub Cut, Tilt, Width, Drive, Glue, Ceiling.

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
| GATE | La réverbe du kick hachée par un motif de 16 pas calé sur la mesure | longueur de chaque pas (15–100 %) | motif : Offbeat, Gallop, Roll, Stutter, Syncope, Dotted, Tresillo, Full |
| ROLL | Ligne de basse roulante : une note courte sur chaque pas actif, accordée sur le kick | décroissance 40–300 ms, et du sinus vers la dent de scie | motif : Roll, Offbeat, Gallop, Octave, Fifth, Minor, Acid, Sparse |
| REVERSE | La réverbe du kick enregistrée après chaque frappe puis rejouée à l'envers, pour finir pile sur le kick suivant | durée de la réverbe 0,6–4 s | longueur 1/16–1 temps |
| TAPE | Écho à bande : pleurage, scintillement et saturation dans la boucle, timbre qui s'assombrit avec l'usure | usure | division 1/16…3/8 |

GATE et ROLL suivent la mesure du transport ; à l'arrêt, une horloge calée sur les kicks prend le relais (mesure en 4/4).

L'accord suit la hauteur du kick, mesurée entre 60 et 200 ms après chaque frappe. Les modules accordés utilisent la mesure du kick précédent. En mode Manual, c'est `Note` qui fait foi. `Pitch` transpose les deux.

## Mesures (banc d'essai, kick synthétique à 128 BPM)

- Détection : 32/32 kicks de 42 à 65 Hz, à 0 dB comme à −16 dB, sans fausse détection avec des charleys forts sur les contretemps, et 32/32 avec des kicks à la croche.
- Hauteur suivie à ±0,5 Hz (42,5 / 50,3 / 58,1 / 65,1 Hz pour 42 / 50 / 58 / 65).
- Les 15 modules sortent entre −10,6 et −13,8 dB RMS en solo. Les presets gardent la balance kick/rumble de la v1.0 : Rumble à 0 dB, et seuls les sons qui sortaient de la plage de la v1.0 (−8,5 à −15,6 dB en solo) y sont ramenés.
- host_sim du SDK : 20 PASS, 0 avertissement, 0 échec.
- CPU (v1.5) : environ 7–8 % mesurés sur Live III en v1.4. La v1.5 fait 25 % d'instructions en moins sur les 16 presets de la banque (de −12 à −32 % selon le preset), avec un son identique à 0,1 dB près : réverbe FDN à demi-fréquence (tout ce qu'elle alimente est filtré sous 2 kHz), Bass Mono en mid/side (5 filtres au lieu de 10, résultat identique), slots mono traités en mono, délai Offbeat court-circuité à 0, gains et décroissances calculés au changement de réglage plutôt qu'à chaque échantillon.
- CPU sur desktop : 0,28 % du temps réel sans slot, 0,4–0,8 % pour les presets, 0,55–1,2 % avec 4 slots du même module. Le SDK estime le facteur pour les MPC 32 bits (Cortex-A17 : Live, Live II, One, One+, X, X SE, Key, Force) à ×15–25, soit environ 6–19 % d'un cœur pour les presets. La Live III (64 bits) est nettement plus rapide. Ces chiffres **restent à confirmer sur la machine**.

## Limites connues (v1)

- Pas de « look-ahead » sur le limiteur (aucune latence ajoutée) : attaque instantanée, puis un écrêtage dur au plafond par sécurité.
- Le texte de Time/Char dépend du module. Après un changement de module, il se met à jour au prochain toucher du contrôle.
- Les 16 slots de la banque live gardent leurs noms d'usine, même après un STORE (le nom d'un preset utilisateur, lui, est libre).
- Les presets d'usine au format `.xpl` (v1.1 à v1.3) étaient refusés par la Live III (« This state file is not for MPCrumble »). Depuis la v1.4, les sons d'usine passent par la liste de programmes du plugin, et le dossier `Presets/` n'existe plus. L'enregistrement de presets utilisateur depuis la MPC reste à vérifier sur la machine.
- Pas d'entrée sidechain externe : la MPC ne donne que 2 entrées à un effet.
- Le changement de preset déclenché par MPCrumble Ctrl a été testé entre deux bibliothèques chargées séparément sur Linux, mais **pas encore sur une MPC**.

## Fichiers

- `src/MPCrumble.cpp` : paramètres, presets, changement en live, duck, pump, master, limiteur.
- `src/rumble_dsp.h` : détecteur de kick et de hauteur, FDN, Hilbert, les 15 modules.
- `src/rumble_bus.h` : le lien avec MPCrumble Ctrl (copie identique dans les deux projets).

Licence MIT. Tout le DSP est original ; les coefficients du transformateur de Hilbert sont ceux, publics, d'Olli Niemitalo.
