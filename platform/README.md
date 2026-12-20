# Maison intelligente : plateforme (base MySQL, règles, tableau de bord)

## Prérequis
Docker Desktop. Python 3 + `pip install paho-mqtt` pour le simulateur (facultatif).

## Installation
1. `copy .env.example .env` (Windows) ou `cp .env.example .env`, puis **remplacer toutes les valeurs** :
   mots de passe MySQL, `HMAC_KEY` (`openssl rand -hex 32`, la même que celle de la passerelle), `OWNER_PASSWORD`,
   `NR_ADMIN_*` (éditeur), `NR_DASH_*` (tableau de bord), `CREDENTIAL_SECRET`.
2. `docker compose up -d --build`
3. Éditeur Node-RED : http://localhost:1881 (identifiant `NR_ADMIN_USER`). Menu ☰ > Import > `nodered/flows_complet.json` > Deploy.
4. Tableau de bord : http://localhost:1881/dashboard/maison (identifiant `NR_DASH_USER`).

Ports : Mosquitto 1884 (interne 1883), Node-RED 1881.

## Pont EMQX (Wokwi)
Copier `mosquitto/conf.d/bridge.conf.example` en `bridge.conf`, y mettre le mot de passe reçu en privé (jamais dans git),
puis `docker compose restart mosquitto`. Le certificat de l’AC (`mosquitto/emqx-ca.crt`) est déjà dans le dépôt.

## Tests sans ESP32
    python simulateur/fake_devices.py --port 1884                 # objets simulés
    python simulateur/fake_devices.py --port 1884 --no-reply      # appareil muet : échec après 5 s (T4)
    python simulateur/fake_devices.py --port 1884 --scenario gas  # fuite de gaz
    python simulateur/fake_devices.py --port 1884 --card 11223344 --hmac-key <HMAC_KEY>   # présenter une carte

## Persistance (T2)
`docker compose down` puis `docker compose up -d` : les données restent (volumes nommés).
`docker compose down -v` efface tout.

## Contenu de flows_complet.json
- Onglet « Passerelle TEMPORAIRE » : remplace la vraie passerelle (received_at, HMAC des cartes, relais des commandes, du mode et des seuils).
- Onglet « Plateforme » : ingestion MySQL, règles S1 S2 S5 S6, cartes S3/S4, commandes avec cmd_id, journal, paramètres, pages du tableau de bord.
