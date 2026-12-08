# Démo Smart Airport — Windows + WSL2

Le tableau de bord lance et observe le véritable exécutable `core/build/smart_airport`.
Il n’est pas requis pour que le core tourne et journalise. P2, P3, P4, P5 et P6
exécutent actuellement leurs fonctions dans le processus core; P1 (serveur AI)
est lancé séparément par le serveur de démo. Le port 5060 n’est donc pas un
listener Node A autonome dans cette démo.

## Préparer et lancer

Dans PowerShell, compiler avec les avertissements traités comme erreurs et lancer
les tests automatisés :

```powershell
wsl.exe -d Ubuntu-24.04 -- bash -lc "cd /mnt/c/Projects/smart-airport && make -C core CFLAGS='-std=c11 -O2 -Wall -Wextra -Wpedantic -Werror' && make -C network test"
```

Dans un terminal PowerShell séparé, lancer le tableau :

```powershell
wsl.exe -d Ubuntu-24.04 -- bash -lc "cd /mnt/c/Projects/smart-airport && bash network/demo/run_demo.sh"
```

Ouvrir **http://localhost:8765** dans le navigateur Windows. La commande
alternative dans un terminal WSL2 à la racine du dépôt est :

```sh
bash network/demo/run_demo.sh
```

Le serveur écoute sur `0.0.0.0:8765` et affiche son URL de lancement.
Les logs persistants sont sous `network/results/demo/`; pour les suivre depuis
PowerShell :

```powershell
Get-Content C:\Projects\smart-airport\network\results\demo\core.log -Wait
Get-Content C:\Projects\smart-airport\network\results\demo\ai.log -Wait
```

Le bouton **Start scenario** lance P1 et le core. **Restart AI** lance seulement
P1 si le scénario ne tourne pas; **Kill AI** arrête le processus P1 géré par cette
démo. Si un autre programme occupe le port 5050, arrêtez-le avant de lancer un
scénario. **Reset** arrête les processus lancés par l’interface et réinitialise
les fichiers d’état. **Show connections** interroge `ss -tnp`; cette commande
nécessite WSL/Linux. Les exports JSON et CSV contiennent l’état/journal réellement
observé.

## Scénario de présentation

Valeurs par défaut : TU701, lecture retard 25 min, file 150, G12 indisponible
(politique P3), x100 et TCP loopback. P6 fixe actuellement le vol décidé et les
caractéristiques de son appel AI; modifier le capteur P2 ne reconfigure pas ces
caractéristiques. x1 et x2 utilisent les délais du scénario; x100 raccourcit
seulement les délais des événements.

Déroulé conseillé :

1. Cliquer **Restart AI** et vérifier l’état B `UP` (processus géré vivant et
   port 5050 acceptant TCP).
2. Choisir TCP, x100 et les valeurs professeur, puis **Start scenario**.
3. Observer les lectures capteur et événements transmis, le résultat AI,
   l’ordonnanceur, l’allocation de ressource et les compteurs consignés.
4. Après le scénario, AI reste vivant : son état devient `FINISHED`, pas `DOWN`.
5. Pour observer une panne, lancer un run x1 et utiliser **Kill AI** pendant
   l’exécution. P6 garde actuellement un client socket direct avec sa logique de
   retry/fallback; ce comportement n’est pas un échec rapide garanti par P5.
6. Cliquer **Restart AI**. La carte et l’état du processus sont mis à jour; une
   requête déjà échouée n’est pas nécessairement rejouée par le core.

Les résultats de benchmark affichés proviennent du fichier existant
`network/results/highload/tcp_summary.csv` (TCP loopback, 10 000 messages par
essai, trois essais). Ils sont séparés des mesures du run courant. Les latences
one-way P5 sont horodatées à la réception; le core ne fournit pas de RTT
applicatif.

## Testé

- Tests HTTP automatisés du HTML, JSON statut/journaux, connexions, exports JSON,
  CSV et ZIP, validation d’entrée, états AI, et scénario professeur accéléré sont
  inclus dans `make -C network test`.
- Le dashboard utilise les sorties du core, le statut des processus, le port AI,
  les logs P1/P5, les fichiers de benchmark déjà présents et `ss` lorsqu’il est
  disponible.
- Compilation et exécution POSIX à effectuer sous WSL2 Ubuntu 24.04; la page est
  accessible depuis le navigateur Windows via `localhost`.

## Non testé

- Topologie multi-PC, mesure réseau hors loopback, disponibilité réelle en
  production, compatibilité avec plusieurs systèmes d’exploitation.
- Capture de screenshots automatisée du navigateur, sauf si un navigateur
  headless est explicitement installé et exécuté dans WSL2.
- Reconstruction d’un Gantt à partir des instants d’exécution : les logs P4
  donnent budgets C/T/D et temps de réponse, mais pas les instants start/end.

## Limites connues

- P6 utilise encore son socket AI direct vers P1 sur TCP 5050; ce chemin contourne
  P5. Le patch dans `network/patches/decision_socket_removal.patch` est une
  proposition seulement et n’est pas appliqué. Les compteurs P5 ne prouvent pas
  que cet échange direct AI passe par P5.
- P2 et la décision P6 sont dans le même processus core; les cartes A/C ne sont
  pas des processus indépendants. En mode TCP, 5070 est le listener C; il n’y a
  pas de listener A distinct en 5060.
- Le test de réseau est limité au loopback WSL2; aucun test multi-PC n’est revendiqué.
- P3 garde G12 indisponible conformément à son code actuel. Les états de bus ne
  figurent pas dans le journal core et sont affichés `not measured`.
- Les métriques P5 de fin du core ne sont disponibles qu’après sa terminaison.
  RTT applicatif, flux continu de latence, et mesure `send_msg()` dans le core
  complet sont `not measured`.
- Une erreur AI asynchrone n’éveille pas nécessairement un `recv_msg()` déjà en
  attente. P6 peut suivre sa propre temporisation/retry avant le fallback.
- x100 réduit seulement la durée simulée du scénario; il ne simule pas un
  raccourcissement artificiel des latences mesurées.
