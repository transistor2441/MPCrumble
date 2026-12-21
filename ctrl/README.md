# MPCrumble Ctrl v1.0

La télécommande MIDI de MPCrumble. Sur MPC, un effet d'insert ne reçoit aucun MIDI. Ce petit instrument **silencieux** reçoit les notes, CC et Program Change d'une piste et les transmet aux instances de MPCrumble. C'est ce qui permet de changer de preset de rumble en live.

## Mise en place

1. Mettre MPCrumble en insert sur la piste du kick (Link = A par défaut).
2. Sur une autre piste (MIDI ou plugin), charger **MPCrumble Ctrl** comme instrument. Tout ce qui arrive sur cette piste (pads, séquence, contrôleur externe) le pilote.
3. Jouer : C1…D#2 = presets 1…16, E2 = précédent, F2 = suivant. Program Change n = preset n+1. CC 102 (par défaut) en zones : le fader parcourt les 16 presets.

MPC OS 3.10.1 ou plus et External Plugin Support activé (Preferences → Enhancements (Beta)). Ce plugin est un instrument : il ne tourne pas sur la MPC Sample.

## Réglages

| Réglage | Rôle |
|---|---|
| Channel | Omni ou 1–16 |
| Link | All, ou seulement les MPCrumble réglés sur A, B, C ou D |
| Notes / Base Note | notes → presets, à partir de Base Note (C1 = 36 par défaut) |
| Prog Chg | Program Change → preset (modulo 16, Bank Select ignoré) |
| CC / CC Number / CC Mode | Value : valeur 0–15 = preset 1–16 ; Zones : 0–127 découpé en 16 |
| Last | affiche le dernier preset envoyé |

## Comment ça marche

Les deux plugins sont chargés dans le même processus MPC, mais comme deux bibliothèques séparées. Le premier qui démarre crée une petite zone mémoire (environ 100 octets) et en note l'adresse dans une variable d'environnement du processus. L'autre la retrouve par là. Aucun fichier, aucun réglage système, rien hors du processus MPC. Voir `src/rumble_bus.h`.

Licence MIT.
