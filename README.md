# XIAO-ESP32C6-DS18B20
Sonde de température pour piscine en Zigbee avec accu


1. Présentation du projet
Ce document présente la réalisation d’une sonde de température Zigbee autonome pour piscine.
Le projet repose sur un XIAO ESP32C6, une sonde DS18B20 et une communication Zigbee vers Home Assistant.
1.1 Objectifs de la sonde Zigbee pour piscine
Mesure fiable, faible consommation, longue autonomie et intégration domotique.

La sonde de température Zigbee pour piscine utilisera:

Un XIAO ESP32C6 et une sonde de temperature Dalas DS18B20

Le XIAO ESP32C6 fonctionnera avec une antenne externe pour améliorer la portée Zigbee.

Étant une version sur batterie l’ensemble doit être économe en énergie.

Pour cela l’ESP32C6 sera mis en mode veille profonde (deep sleep) entre les mesures pour économiser accumulateur.

L’alimentation est effectuée par un accumulateur 18650.

La version 4_1 ajoute la mise en veille profonde (deep sleep) entre les mesures pour économiser la pile.

1.2 Évolution vers la version basse consommation
Le XIAO passe presque tout son temps en deep sleep (15 µA de consommation annoncée par Seeed Studio pour la carte).
1.3 Principe général de fonctionnement
Toutes les WAKE_INTERVAL_S secondes (5 min) il se réveille et exécute UN cycle, puis se rendort :
 Réveil → mesure du DS18B20 (radio ÉTEINTE) → faut-il envoyer ?
                                                                                              ├─ non : → retour immédiat en veille
                                                                                              └─ oui : → démarre Zigbee, 
→ se rattache au réseau,
                                                                                                             → envoie la température, 
                                                                                                             → retour en veille
    Envoi décidé si l'UNE de ces conditions est vraie :
      - c'est un démarrage à froid (mise sous tension, RESET, téléversement),
      - rien n'a encore été envoyé,
      - la température a changé d'au moins TEMP_DELTA_C depuis le DERNIER ENVOI,
      - MAX_SILENCE_S secondes se sont écoulées depuis le dernier envoi ("signe de vie").

La radio Zigbee est de loin le plus gros consommateur : ne pas l'allumer à chaque  réveil est  l'essentiel du gain d'autonomie.
 À chaque réveil le programme repart de zéro : setup() contient tout le cycle, loop() ne sert plus.
Seules les variables déclarées RTC_DATA_ATTR survivent au sommeil (mémoire RTC).

<img width="945" height="709" alt="image" src="https://github.com/user-attachments/assets/e1fe0cdc-8f14-4c15-8b15-18d0942f7852" />
<img width="644" height="483" alt="image" src="https://github.com/user-attachments/assets/d5a0c074-673f-400c-8288-a9f53c20d769" />
