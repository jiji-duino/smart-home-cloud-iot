-- Maison intelligente : schéma de la base (cahier des charges, section 8.3)
-- Exécuté automatiquement au premier démarrage du conteneur MySQL.
SET NAMES utf8mb4;

-- Mesures de télémétrie. "vals" garde le JSON "values" tel quel :
-- on n'a pas à deviner les noms de champs du firmware.
CREATE TABLE IF NOT EXISTS measurements (
  id          BIGINT AUTO_INCREMENT PRIMARY KEY,
  room        VARCHAR(20)  NOT NULL,
  device_id   VARCHAR(64)  NOT NULL,
  vals        JSON         NOT NULL,
  ts          DATETIME(3)  NOT NULL,
  received_at DATETIME(3)  NOT NULL,
  INDEX idx_meas_device_ts (device_id, ts),
  INDEX idx_meas_room_ts (room, ts)
) ENGINE=InnoDB;

-- État désiré (demandé) et rapporté (confirmé) de chaque équipement.
CREATE TABLE IF NOT EXISTS device_states (
  device_id    VARCHAR(64) PRIMARY KEY,
  room         VARCHAR(20) NOT NULL,
  desired      JSON NULL,
  reported     JSON NULL,
  desired_at   DATETIME(3) NULL,
  reported_at  DATETIME(3) NULL,
  online       TINYINT(1) NOT NULL DEFAULT 0,
  updated_at   TIMESTAMP(3) NOT NULL DEFAULT CURRENT_TIMESTAMP(3) ON UPDATE CURRENT_TIMESTAMP(3)
) ENGINE=InnoDB;

-- Commandes : pending -> confirmed, ou failed après ~5 s sans réponse.
CREATE TABLE IF NOT EXISTS commands (
  cmd_id       VARCHAR(40) PRIMARY KEY,
  room         VARCHAR(20) NOT NULL,
  device_id    VARCHAR(64) NOT NULL,
  payload      JSON NOT NULL,
  status       ENUM('pending','confirmed','failed') NOT NULL DEFAULT 'pending',
  created_at   DATETIME(3) NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
  confirmed_at DATETIME(3) NULL,
  INDEX idx_cmd_status (status),
  INDEX idx_cmd_created (created_at)
) ENGINE=InnoDB;

-- Événements et alertes (page Journal : filtres pièce, type, période).
CREATE TABLE IF NOT EXISTS events (
  id           BIGINT AUTO_INCREMENT PRIMARY KEY,
  room         VARCHAR(20) NOT NULL,
  device_id    VARCHAR(64) NULL,
  type         VARCHAR(40) NOT NULL,
  severity     ENUM('info','warning','critical') NOT NULL DEFAULT 'info',
  message      VARCHAR(255) NOT NULL,
  details      JSON NULL,
  created_at   DATETIME(3) NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
  INDEX idx_ev_created (created_at),
  INDEX idx_ev_room_type (room, type)
) ENGINE=InnoDB;

-- Cartes RFID autorisées : seulement le HMAC de l'UID, jamais l'UID brut.
CREATE TABLE IF NOT EXISTS cards (
  id        INT AUTO_INCREMENT PRIMARY KEY,
  uid_hmac  CHAR(64) NOT NULL UNIQUE,
  label     VARCHAR(60) NOT NULL,
  active    TINYINT(1) NOT NULL DEFAULT 1
) ENGINE=InnoDB;

-- Seuils et paramètres modifiables depuis la page Paramètres.
CREATE TABLE IF NOT EXISTS settings (
  name        VARCHAR(40) PRIMARY KEY,
  value       DOUBLE NOT NULL,
  unit        VARCHAR(10) NULL,
  label       VARCHAR(80) NOT NULL,
  updated_at  TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP
) ENGINE=InnoDB;

-- Petit état global (mode présence/absence, etc.) qui survit au redémarrage.
CREATE TABLE IF NOT EXISTS system_state (
  k          VARCHAR(40) PRIMARY KEY,
  v          VARCHAR(100) NOT NULL,
  updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP
) ENGINE=InnoDB;

INSERT IGNORE INTO system_state (k, v) VALUES ('mode', 'presence');

-- Valeurs initiales du cahier (section 6.5), à calibrer.
INSERT IGNORE INTO settings (name, value, unit, label) VALUES
 ('temp_high',        28,    '°C', 'Température : seuil haut'),
 ('temp_low',         26,    '°C', 'Température : seuil bas'),
 ('gas_attention',         3740,  'ADC','Gaz : seuil attention'),
 ('gas_critical',         3890,  'ADC','Gaz : seuil critique'),
 ('lux_high',         2500,  'ADC','Luminosité : seuil haut'),
 ('lux_low',          1500,  'ADC','Luminosité : seuil bas'),
 ('presence_ratio',   0.6,   '',   'Présence : % de la distance à vide'),
 ('confirm_timeout',  5,     's',  'Délai de confirmation des commandes'),
 ('exit_delay',       30,    's',  'Temporisation de sortie (mode absence)'),
 ('lamp_off_delay',   30,    's',  'Lampe : extinction sans présence'),
 ('door_open_time',   10,    's',  'Porte : durée d''ouverture'),
 ('card_max_fail',    5,     '',   'Verrouillage : cartes invalides max'),
 ('card_fail_window', 600,   's',  'Verrouillage : fenêtre de comptage'),
 ('lockout_time',     30,    's',  'Verrouillage : durée');
