# Maison intelligente : projet Cloud Computing & IoT

Projet de fin de module Cloud Computing & IoT (sujet 2 : maison intelligente), S5 Informatique Appliquée, Faculté des Sciences d’Oujda, 2026-2027. Encadrant : Pr. Mustapha Belouch.
Une maison de quatre pièces est simulée sur un ESP32 dans **Wokwi**. Les capteurs et actionneurs communiquent en **MQTT sur TLS** avec un broker **EMQX Cloud**. Un pont **Mosquitto** relie EMQX à une plateforme locale sous **Docker Compose** : **Node-RED** (passerelle et plateforme, tableau de bord Dashboard 2.0) et **MySQL**.

**Équipe :**
- Jihane Chouiter (rôle A, objets) : circuit Wokwi, firmware ESP32, liaison MQTT/TLS avec EMQX, tests des objets
- Hasnae Harkat (rôle B, Node-RED) : passerelle, flux de la plateforme, règles S1 à S6, modes
- Soukaina Zizi (rôle C) : tableau de bord, MySQL, Docker Compose, Mosquitto et pont vers EMQX, sécurité

![Circuit Wokwi](docs/circuit_wokwi.png)

## Architecture

```
ESP32 (Wokwi) ──MQTT/TLS 8883──► EMQX Cloud ◄──pont──► Mosquitto local ──► Node-RED ──► MySQL
  sh/home/<piece>/<appareil>/<canal>       home/...  →  cloud/home/...       │
                                                                             └──► Tableau de bord
```

1. L'ESP32 publie sur `sh/home/<piece>/<appareil>/<canal>` et s'abonne à `sh/home/+/+/cmd`, `sh/home/system/mode` et `sh/home/system/settings`.
2. Le pont Mosquitto transforme `sh/home/...` (EMQX) en `home/...` (local), dans les deux sens.
3. La passerelle Node-RED valide le JSON, ajoute `received_at`, remplace l'UID RFID par un HMAC-SHA256 et republie sur `cloud/home/...`.
   La passerelle et la plateforme sont deux onglets d’un même conteneur Node-RED (port 1881).
4. La plateforme Node-RED enregistre tout dans MySQL, applique les règles (S1 à S6), envoie les commandes (suivies par `cmd_id`) et sert le tableau de bord.

## Pièces et objets

| Pièce | Capteurs | Actionneurs | Broches ESP32 |
|---|---|---|---|
| Entrée | Lecteur RFID MFRC522 | Servo (porte), buzzer | SDA 5, SCK 18, MOSI 23, MISO 19, RST 22 · servo 13 · buzzer 2 |
| Salle de bain | HC-SR04 (présence), photorésistance | Lampe (LED) | TRIG 27, ECHO 36 · LDR 34 · lampe 25 |
| Chambre | DHT22, interrupteur de fenêtre | Relais du ventilateur (climatisation) | DHT 4 · fenêtre 16 · relais 32 |
| Cuisine | MQ-2 (gaz) | Relais (vanne de gaz), LED RGB, buzzer | MQ-2 35 · relais 14 · R 15, G 33, B 17 · buzzer 26 |

## Scénarios

- **S1 Salle de bain :** quand quelqu'un est présent et qu'il fait sombre, la lampe s'allume. Elle s'éteint 30 s après le départ.
- **S2 Chambre :** le ventilateur démarre au-dessus de 28 °C et s'arrête en dessous de 26 °C. Il se met en pause si la fenêtre est ouverte.
- **S3 Entrée :** une carte valide ouvre la porte pendant 10 s, avec un bip.
- **S4 Verrouillage :** après 5 cartes invalides en 10 min, la porte se verrouille pendant 30 s et l'alarme sonne.
- **S5 Cuisine :** la LED passe au vert, à l'orange ou au rouge selon le gaz. Au seuil critique, l'ESP32 ferme la vanne lui-même, sans réseau. Seul le propriétaire peut la rouvrir, et seulement quand l'air est redevenu sûr.
- **S6 Mode absence :** après un délai de sortie de 30 s, une fenêtre ouverte ou une présence dans la salle de bain déclenche l'alerte et l'alarme. Une carte valide ou le bouton du tableau de bord désarme le système, sauf pendant un verrouillage S4.

## Format des messages

```json
{ "id": "bedroom-climate-01", "ts": "2026-12-07T10:15:00Z", "values": { "temperature_c": 29.9, "humidity_pct": 37 } }
```

| Canal | Rôle | Retenu |
|---|---|---|
| `telemetry` | Mesures périodiques | non |
| `state` | État rapporté, avec `cmd_id` en réponse à une commande | oui |
| `cmd` | Ordre envoyé à l’équipement | non |
| `event` | Événement ponctuel (carte, fenêtre, gaz critique…) | non |
| `status` | En ligne / hors ligne (Last Will sur `home/system/esp32/status`) | oui |
| `system/mode`, `system/settings` | Mode et seuils envoyés par la plateforme | oui |

Une commande passe « en attente », puis « confirmée » quand l’état revient avec le même `cmd_id`, ou « échec » après environ 5 s.

## Contenu du dépôt

```
firmware/                  Sketch Wokwi de l'ESP32
  sketch.ino               Firmware complet (4 pièces, S1 à S6, MQTT/TLS)
  diagram.json             Circuit Wokwi
  libraries.txt            Bibliothèques Wokwi
  secrets.example.h        Modèle de secrets.h (Wi-Fi, EMQX, certificat)
platform/                  Plateforme Docker (voir platform/README.md)
  docker-compose.yml       MySQL + Mosquitto + Node-RED
  .env.example             Modèle des mots de passe
  mosquitto/               Configuration, certificat de l'AC d'EMQX, pont EMQX (conf.d/bridge.conf.example)
  nodered/                 Dockerfile, settings.js, flux Node-RED
  mysql/init.sql           Schéma de la base (créé au premier démarrage)
  simulateur/              Faux objets Python pour tester sans ESP32
docs/                      Captures et schémas
```

## Lancer le projet

**Firmware (Wokwi)**
1. Créez un projet ESP32 sur [wokwi.com](https://wokwi.com) et collez-y `sketch.ino`, `diagram.json` et `libraries.txt`.
2. Ajoutez un onglet `secrets.h` à partir de `secrets.example.h`, avec l'adresse EMQX et le mot de passe de `wokwi_user`.
3. Lancez la simulation. Le moniteur série affiche chaque message publié. Il accepte aussi des commandes du type `lamp {"values":{"on":true}}`.

**Plateforme (Docker)** : suivez [platform/README.md](platform/README.md).

## Sécurité

- `secrets.h`, `.env` et `bridge.conf` ne sont jamais publiés (voir `.gitignore`).
- Les comptes EMQX ont des ACL par utilisateur : tout est refusé par défaut.
- L’UID d’une carte part en clair de l’ESP32 ; la passerelle le remplace par un HMAC-SHA256 avant qu’il atteigne la plateforme. La base ne stocke que ce HMAC.
- Les actions sensibles du tableau de bord (vanne, verrou, alarme) demandent le mot de passe du propriétaire.

## Limites connues

- Le firmware garde `STANDALONE_DEMO 1` : il applique lui-même les règles des scénarios pour la démonstration dans Wokwi. Elles doublent celles de Node-RED tant que le drapeau n’est pas passé à 0.
- PubSubClient ne publie qu’en QoS 0, alors que le contrat prévoit le QoS 1 pour `state`, `cmd` et `event`.
- Le Mosquitto local accepte les connexions anonymes et n’a pas d’ACL (seul EMQX est protégé).
- Passerelle et plateforme sont dans un seul conteneur Node-RED (deux onglets), pas dans deux instances séparées.
- Le tableau de bord regroupe les quatre pièces sur l’accueil au lieu d’une page par pièce.
- L’import des flux dans Node-RED reste manuel.
