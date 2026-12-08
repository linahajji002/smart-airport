# Démonstration complète Smart Airport sous Windows/WSL2

L'interface lance le vrai `core/build/smart_airport`, pas le node C jouet de P5.
Le core exécute les événements/moniteurs P2, les ressources P3, le scheduler P4,
le transport P5 (TCP ou local) et la logique de décision P6. Le serveur AI P1 est
lancé comme processus séparé. Les journaux du core et de P1 restent enregistrés
sous `network/results/demo/`; l'interface ne remplace pas la console.

## Préparation et commandes PowerShell

Depuis PowerShell, compiler puis tester :

```powershell
wsl.exe -d Ubuntu-24.04 -- bash -lc "cd /mnt/c/Projects/smart-airport && make -C core && make -C network test"
```

Démarrer l'interface dans un terminal PowerShell :

```powershell
wsl.exe -d Ubuntu-24.04 -- bash -lc "cd /mnt/c/Projects/smart-airport && python3 network/demo/demo_server.py"
```

Ouvrir `http://127.0.0.1:8765` dans le navigateur Windows. Choisir le retard,
la file, le mode de transport, puis la vitesse. `x100` est conseillé pour la
présentation; `x1` reproduit le temps réel. Le scénario professeur est TU701,
25 minutes, G12 indisponible et file 150.

Dans un autre terminal PowerShell, suivre les sorties brutes :

```powershell
Get-Content C:\Projects\smart-airport\network\results\demo\core.log -Wait
```

Les contrôles **Kill AI server** et **Restart AI server** contrôlent le processus
P1 démarré par le serveur de démo. **Reset** arrête le core et P1.

## Limites d'intégration visibles

- Dans le core actuel, P2 et P6 sont dans le même processus : Node A n'a pas de
  processus/listener distinct sur 5060. En mode TCP, le listener Node C est sur
  5070; P1 écoute sur 5050.
- Le core P6 conserve son client AI direct : sa requête P1 contourne le bridge P5
  jusqu'à acceptation/application du patch. Les messages du core via P5 sont
  néanmoins comptés dans les métriques P5 de fin de processus.
- Le code P3 initialise G12 indisponible; l'interface l'affiche et ne prétend pas
  modifier cet état.
- P6 utilise actuellement TU701 et des caractéristiques AI fixes (retard AI=20,
  etc.). Le champ retard change la lecture P2, mais ne reconfigure pas le modèle.
- Le core ne mesure pas de RTT applicatif. L'interface l'indique au lieu
  d'inventer une valeur. Les compteurs P5 finaux apparaissent lorsque le core
  se termine.

## Script oral de cinq minutes

1. Démarrer l'interface et montrer P1/P2/P3/P4/P5/P6 ainsi que la note sur les
   composants intégrés dans le même processus.
2. Choisir TCP, x100, TU701, retard 25 et file 150; lancer le scénario.
3. Observer T1/T2, l'événement G12, le score P1, la réservation G15 par P3,
   la politique EDF P4 et les statistiques P5 à la fin.
4. Relancer et cliquer rapidement sur **Kill AI server** pour montrer le banner
   de panne et le fallback P6; le résultat de la requête déjà échouée n'est pas
   rejoué automatiquement.
5. Cliquer **Restart AI server**, puis présenter les journaux conservés dans
   `network/results/demo/`.
