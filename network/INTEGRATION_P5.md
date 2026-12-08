# Phase 7 - Integration P5 honnête

## Périmètre réel testé

### P1 - AI server
Testé : serveur P1 réel sur `127.0.0.1:5050`, modèle chargé une fois, réponse JSON
avec `risk=0.8755`, `inference_ms` mesuré et champ `ts`. Le cas professeur a obtenu
`risk=0.8755` depuis P1. P1 a été arrêté/redémarré dans les tests P5
`ai_test_driver: fast_fail_under_1ms/background_reconnect_after_restart`.

Non testé ici : entraînement complet ou précision du modèle comme validation fonctionnelle
hors objectif P5.

### P2 - injector et monitors
Testé : `load_scenario()`, T1/T2 en threads réels, seuil retard >=10 minutes,
spike queue >=100 avec hystérésis, gate/AI/queue directs. Run normal x1 : 4 lignes,
T1=1, T2=1, 2 directs, `send_failures=0`. Run overload x2 : durée 90.042 s,
T1=1, T2=1, `send_failures=0`.

Non testé : toute propriété temps-réel physique multi-PC ou charge P2 supérieure.

### P3 - resources
Testé via le core local : allocations réelles TU701 -> G15, TU702 -> G18,
et décision finale locale. P3 race/demo existe mais P5 ne garantit pas l’ordre des
ressources sous charge.

Non testé par l’intégration séparée P2→P5→P1 : aucune passerelle P3 P5 Node C
n’est présente dans `node_decision.c`; P3 est exercé seulement par le core P6.

### P4 - scheduler
Testé dans les runs core mis à jour : politique EDF, jobs find_gate/compute_path/notify,
aucun deadline miss signalé dans les runs accélérés. Le patch temporaire a montré
EDF dans les logs.

Non testé : exécution P4 sous une charge P2/P5 distribuée physique,
et garanties SCHED_FIFO (explicitement désactivées).

### P5 - distributed communication
Testé : build P5 avec `-Wall -Wextra -Wpedantic -Werror`,
`make -C network test`, local queue, framing, fragmentation, longues frames,
malformed JSON, 3 vols concurrents, AI down en 3 us, reconnection.
Separés TCP : Node A 5060, Node C 5070, P1 5050; snapshot réel
`ss` a montré les listeners des trois ports. Le snapshot du professeur a aussi montré
des connexions ESTAB A↔C.

Non testé : traffic 5050 ESTABLISHED en permanence (connexion courte P5→P1);
latence cross-PC; TSAN/helgrind n’est pas le résultat principal de cette intégration.

### P6 - core
Testé : build local avec GCC/WSL2, `make run` normal local et `run-overload` local,
résultats réels risk/gate. Normal local : `risk=0.8700`, `gate=G15`,
end-to-end `1525.945 ms`, source=fallback. Overload local : `risk=0.8755`,
`gate=G15`, end-to-end `385.669 ms`, source=server.

## Runs séparés réels

Normal TCP x1 : P2 a envoyé 4 lignes sur 180.015 s, T1/T2 chacun une détection,
aucun send failure. Node C a reçu les événements et P1 a répondu
`risk=0.8755;inference_ms=0.1708;source=server`.

Overload TCP x2 : P2 a envoyé 4 lignes sur 90.042 s, T1/T2 chacun une détection,
aucun send failure. P1 a répondu `risk=0.8755;inference_ms=0.1300;source=server`.

Cas professeur accéléré x100 : P2 a lu 25 min, G12, 150 personnes.
Node C a reçu T1, G12 et T2, P1 a répondu `risk=0.8755;inference_ms=0.1826`.
Node C a terminé avec `received=4 dropped=0`.

## Patch temporaire P6

`network/patches/decision_socket_removal.patch` a été régénéré contre le
`decision.c` fusionné et passe `git apply --check`. Il a été appliqué uniquement
dans `/tmp/p7_updated_patch`, jamais dans le dépôt.

Les quatre builds/runs temporaires ont terminé avec code 0. Le patch a envoyé
la demande via P5, mais les runs TCP accélérés ont eu `send_msg`/reconnect
avec `-113` au démarrage et sont tombés sur le fallback `risk=0.8700`.
Le run local accéléré a également fini `risk=0.8700 gate=G15 source=fallback`
avec avertissement P5 result mismatch. Ceci doit être accepté comme une limite
de synchronisation/race au démarrage, pas comme une preuve que P1/P5 échouent.

## Known limits

- WSL2 loopback uniquement, pas de test deux-PC.
- P6 possède encore un chemin direct AI dans `decision.c`; il contournait P5
  dans les runs non patchés, et le patch reste en attente d’approbation P6.
- Le P5 `recv_msg` asynchrone ne reçoit pas nécessairement une erreur corrélée
  après une panne AI; `send_msg` down-peer échoue rapidement.
- P5 Node C standalone ne fournit pas le gate P3/P4; la décision P3/P4 est
  mesurée via le core P6 local.
- P4 utilise EDF intégré mais SCHED_FIFO reste désactivé.
- Une panne AI mid-scenario n’a pas été mesurée par le binaire core complet;
  elle est couverte séparément par `ai_test_driver`.

## Commandes

```sh
make -C core
make -C network test
make -C network integration
python3 network/demo/demo_server.py
```
