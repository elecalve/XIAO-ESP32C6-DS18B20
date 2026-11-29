/**
 * ==========================================================================================
 *  DS18B20 → Zigbee → Zigbee2MQTT → Home Assistant
 *  XIAO ESP32C6 (Seeed Studio)  —  Core ESP32 4.0.0  —  OneWireNg 0.14.1
 *
 *  VERSION 4_2 (adaptée au Core 4.0.0) : AVEC MISE EN VEILLE PROFONDE (deep sleep) ENTRE LES MESURES, POUR ÉCONOMISER LA PILE
 *  Base : "OneWireNg ESP32C6 V4 Zigbee corrige.ino" (version toujours éveillée, validée sur carte)
 * ==========================================================================================
 *
 *  1. PRINCIPE
 *  -----------
 *  Le XIAO passe presque tout son temps en deep sleep (15 µA annoncés par Seeed pour la carte).
 *  Toutes les WAKE_INTERVAL_S secondes (5 min) il se réveille et exécute UN cycle, puis se rendort :
 *
 *     réveil → mesure du DS18B20 (radio ÉTEINTE) → faut-il envoyer ?
 *                                                      ├─ non : retour immédiat en veille
 *                                                      └─ oui : démarre Zigbee, se rattache au réseau,
 *                                                               envoie la température, retour en veille
 *
 *  Envoi décidé si l'UNE de ces conditions est vraie :
 *     - c'est un démarrage à froid (mise sous tension, RESET, téléversement),
 *     - rien n'a encore été envoyé,
 *     - la température a changé d'au moins TEMP_DELTA_C depuis le DERNIER ENVOI,
 *     - MAX_SILENCE_S secondes se sont écoulées depuis le dernier envoi ("signe de vie").
 *  La radio Zigbee est de loin le plus gros consommateur : ne pas l'allumer à chaque réveil est
 *  l'essentiel du gain d'autonomie.
 *
 *  À chaque réveil le programme repart de zéro : setup() contient tout le cycle, loop() ne sert plus.
 *  Seules les variables déclarées RTC_DATA_ATTR survivent au sommeil (mémoire RTC).
 *
 *  2. REPÈRES UTILISÉS DANS LES COMMENTAIRES DU CODE
 *  -------------------------------------------------
 *     [IDEM V4]    code repris tel quel de la V4 (validé sur votre carte)
 *     [MODIF]      fonction ou constante de la V4, modifiée pour la veille
 *     [NOUVEAU]    ajout propre à cette version
 *     [SUPPRIMÉ]   élément de la 4 qui n'existe plus ici (mentionné pour mémoire)
 *
 *  3. MODIFICATIONS PAR RAPPORT À LA V4 (toujours éveillée)
 *  --------------------------------------------------------
 *   M1  Deep sleep entre les mesures (goToSleep). setup() exécute un cycle complet ; loop() est vide.
 *   M2  Variables mémorisées en mémoire RTC (rtcLastSentTemp, rtcSecondsSince, rtcLastSleepS,
 *       rtcFailCount, rtcJoined). Elles remplacent lastSentTemp / lastSendMs / lastMeasureMs :
 *       millis() repart de zéro à chaque réveil et ne peut plus mesurer le temps entre deux cycles.
 *   M3  shouldSend(coldBoot, t) : nouvelle signature. Le temps écoulé est compté en SECONDES CUMULÉES
 *       de sommeil (rtcSecondsSince) et non plus avec millis().
 *   M4  La radio n'est allumée QUE si un envoi est nécessaire. La mesure se fait avant, radio éteinte.
 *   M5  Alimentation : l'appareil est TOUJOURS déclaré "sur pile" (USE_BATTERY_CLUSTER est supprimé).
 *       Raison : un appareil qui dort et serait déclaré "secteur" risque d'être marqué hors ligne par
 *       Zigbee2MQTT (il interroge régulièrement les appareils secteur ; d'après sa documentation sur la
 *       disponibilité). Les appareils sur pile sont surveillés passivement (tolérance de 25 h par défaut).
 *       Sans mesure réelle, la pile s'affiche à 100 % en permanence : voir BATTERY_MONITOR.
 *   M6  Mesure de pile OPTIONNELLE (BATTERY_MONITOR, désactivée par défaut) : pont diviseur sur D0.
 *   M7  Délais Zigbee adaptés à un appareil qui dort :
 *         - connexion : 60 s au 1er appairage, 10 s ensuite (le réseau est mémorisé en flash) ;
 *         - pause de 1 s après la connexion (ZB_AFTER_JOIN_MS) et de 0,5 s après l'envoi
 *           (ZB_TX_SETTLE_MS) pour laisser partir les trames avant de couper la radio ;
 *         - démarrage à froid : la carte reste éveillée 45 s de plus (ZB_INTERVIEW_AWAKE_MS) pour que
 *           Zigbee2MQTT termine l'"interview" de l'appareil (un appareil qui dort n'est plus joignable).
 *   M8  Échec de connexion : on se rendort et on réessaie plus tard, avec un intervalle allongé
 *       (×2 … ×6, soit 30 min au plus) au lieu de ESP.restart() qui gaspillerait de l'énergie.
 *   M9  [SUPPRIMÉ] pollBootButton() : l'appareil dort, le bouton ne peut plus être surveillé en continu.
 *       L'effacement du réseau n'est possible que dans la fenêtre au démarrage à froid (askEraseNetwork).
 *   M10 Valeurs par défaut modifiées pour économiser la pile :
 *         TEMP_DELTA_C        0,1 °C → 0,5 °C   (la V4 envoyait dès 0,1 °C ; ici chaque envoi coûte cher)
 *         résolution DS18B20  12 bits → 11 bits (conversion de 750 ms → 375 ms ; pas de 0,0625 → 0,125 °C)
 *         MEASURE_INTERVAL_S  renommé WAKE_INTERVAL_S (même valeur : 300 s)
 *         MAX_SILENCE_S       inchangé (3600 s)
 *   M11 Option expérimentale RF_SWITCH_OFF_IN_SLEEP (désactivée) : coupe le commutateur RF du XIAO
 *       pendant le sommeil. À n'activer que si une mesure de courant montre un gain.
 *   M12 Si l'effacement du réseau est demandé (BOOT), Zigbee est démarré même si la sonde est en panne,
 *       sinon la demande serait perdue.
 *   M13 Serial.begin : délai de 300 ms (au lieu de 1000 ms) pour ne pas gaspiller de temps d'éveil.
 *
 *   M14 [CORE 4.0.0] Nouvelle séquence de démarrage Zigbee (ZigbeeCore.h du Core 4.0.0) :
 *         - ANCIEN (3.3.x) : esp_zb_cfg_t cfg = ZIGBEE_DEFAULT_ED_CONFIG();  Zigbee.begin(&cfg, erase);
 *         - NOUVEAU (4.0.0) : esp_zigbee_device_config_t cfg = ZIGBEE_DEFAULT_ED_CONFIG();
 *                             Zigbee.role(&cfg, erase);   <- PREMIER appel Zigbee (initialise la pile)
 *                             ... setters des endpoints, addEndpoint(), setTimeout() ...
 *                             Zigbee.begin();             <- sans argument : attache les endpoints, démarre
 *       Le type esp_zb_cfg_t n'existe plus : il est remplacé par esp_zigbee_device_config_t.
 *       Les autres appels (setTemperature, report, setPowerSource, batterie, ...) sont inchangés.
 *
 *   Inchangé : readDS18B20() (3 tentatives, rejet de 85 °C), xiaoAntennaSetup(), déclaration de
 *   l'appareil (fabricant "Seeed Studio", modèle "DS18B20-ZB", endpoint 10, plage et tolérance),
 *   broches (DS18B20 sur D2 = GPIO2, bouton BOOT = GPIO9).
 *
 *  4. INDEX DES FONCTIONS
 *  ----------------------
 *   readDS18B20(t)            [IDEM V4]  Lit la température (conversion, CRC, rejet 85 °C, 3 tentatives).
 *   readBatteryVolts()        [NOUVEAU]  Tension de pile via le pont diviseur (si BATTERY_MONITOR 1).
 *   batteryPercent(v)         [NOUVEAU]  Convertit une tension de pile en pourcentage.
 *   configurePowerSource()    [MODIF]    Déclare l'alimentation "pile" à Zigbee (valeurs fixes ou mesurées).
 *   shouldSend(cold, t)       [MODIF]    Décide si un envoi est nécessaire (écart, signe de vie, démarrage).
 *   askEraseNetwork()         [IDEM V4]  Fenêtre de 8 s pour effacer le réseau avec BOOT (démarrage à froid).
 *   xiaoAntennaSetup()        [IDEM V4]  Sélectionne l'antenne du XIAO avant d'allumer la radio.
 *   startZigbee(erase)        [MODIF]    Core 4.0.0 : role() puis déclaration de l'appareil puis begin() ; rejoint le réseau.
 *   sendTemperature(t)        [MODIF]    Envoie la température (et la pile si mesurée) puis attend le départ.
 *   goToSleep(s)              [NOUVEAU]  Programme le réveil et entre en deep sleep.
 *   setup()                   [MODIF]    Exécute un cycle complet à chaque réveil.
 *   loop()                    [MODIF]    Vide : jamais atteinte.
 *
 *  5. CÂBLAGE (XIAO ESP32C6)
 *  -------------------------
 *    DS18B20 rouge  (VCC)  → 3V3
 *    DS18B20 noir   (GND)  → GND
 *    DS18B20 jaune  (DATA) → D2 (= GPIO2)  + résistance 4,7 kΩ entre DATA et 3V3
 *    Accumulateur Li-ion (18650 dans un support) → pastilles BAT+ et BAT- au dos du XIAO.
 *      La carte contient le chargeur. Cellule PROTÉGÉE recommandée. Ne JAMAIS brancher de pile non
 *      rechargeable sur BAT+/BAT- (le chargeur tenterait de la recharger).
 *    Mesure de pile (BATTERY_MONITOR 1), pont diviseur externe :
 *        BAT+ ──[ 2,2 MΩ ]──┬──[ 2,2 MΩ ]── GND      point milieu → D0 (GPIO0) + 100 nF vers GND
 *      (le pont de 2 × 200 kΩ proposé par Seeed consomme environ 10 µA en permanence)
 *
 *  6. RÉGLAGES ARDUINO IDE
 *  -----------------------
 *    Carte : XIAO_ESP32C6  |  Partition Scheme : Zigbee 4MB with spiffs  |  Zigbee Mode : Zigbee ED
 *    USB CDC On Boot : Enabled (pour voir les messages tant que DEBUG_SERIAL vaut 1)
 *    Bibliothèque : OneWireNg 0.14.1 (Gestionnaire de bibliothèques)
 *
 *  7. APPAIRAGE, RÉAPPAIRAGE, REPROGRAMMATION
 *  ------------------------------------------
 *    - Appairage : activer "Permettre de joindre" dans Zigbee2MQTT, puis mettre le XIAO sous tension
 *      (ou RESET). Connexion jusqu'à 60 s, puis 45 s d'éveil pour l'interview, puis veille.
 *    - Effacer le réseau mémorisé : appuyer sur RESET, puis APRÈS le démarrage maintenir BOOT 3 s, dans
 *      les 8 s qui suivent (le message "Maintenir BOOT..." s'affiche). 
 * Attention, NE PAS maintenir BOOT pendant le reset autrement vous serez en mode téléchargement  : GPIO9 bas au démarrage 
 * active le mode téléchargement. 
 *    - Supprimez aussi l'appareil dans Zigbee2MQTT avant de le réappairer 
 *      (le convertisseur est celui de la V4, modèle "DS18B20-ZB").
 *      Si l'appareil était appairé avec la V4 déclarée "secteur", supprimez-le et réappairez : la source
 *      d'alimentation est lue par Zigbee2MQTT à l'interview.
 *    - Reprogrammer : le port USB disparaît pendant la veille. Maintenir BOOT en branchant l'USB, ou
 *      appuyer sur RESET en maintenant BOOT (mode téléchargement), puis relâcher.
 *
 *  8. AUTONOMIE (ESTIMATIONS, À CONFIRMER PAR UNE MESURE DE COURANT)
 *  -----------------------------------------------------------------
 *    Hypothèses : accumulateur 18650 de 3000 mAh dont 90 % utilisables ; veille 17 µA (carte 15 µA +
 *    pont 1 µA + sonde 1 µA) ; réveil sans radio ≈ 0,8 s à 30 mA ; envoi Zigbee ≈ 3,5 s à 60 mA ;
 *    autodécharge du Li-ion 2 % par mois.
 *       Réveil 5 min, un envoi À CHAQUE réveil (pire cas)     ≈ 800 µA   → environ 0,4 an
 *       Réveil 5 min, environ 2 envois par heure              ≈ 214 µA   → environ 1,2 an
 *       Réveil 5 min, 1 envoi par heure (signe de vie seul)   ≈ 155 µA   → environ 1,6 an
 *       Réveil 15 min, environ 1,5 envoi par heure            ≈ 131 µA   → environ 1,9 an
 *       Réveil 15 min, 1 envoi par heure (signe de vie seul)  ≈ 102 µA   → environ 2,3 ans
 *    Leviers : WAKE_INTERVAL_S plus grand, TEMP_DELTA_C plus grand, DEBUG_SERIAL à 0, pont de mesure de
 *    pile de forte valeur, ZB_AFTER_JOIN_MS / ZB_TX_SETTLE_MS réduits avec prudence.
 *
 *  9. LIMITES
 *  ----------
 *    Cette version (4_2) est une adaptation de la 4_1 au Core 4.0.0 (qui fonctionnait avec le Core 3.3.13).
 *    Elle doit être validée sur carte : appairage, réveils, reconnexion rapide (10 s). Le sommeil,
 *    la conservation de la mémoire RTC et le comportement avec Zigbee2MQTT sont à confirmer sur votre
 *    carte (le journal série affiche "depuis dernier envoi : N s" à chaque réveil sur minuteur).
 *
 * POUR LES PREMIERS ESSAIS  
 * ------------------------
 *  - Mettez WAKE_INTERVAL_S 60UL pour voir les réveils plus vite.
 *  - Gardez DEBUG_SERIAL 1 : le journal affiche « depuis dernier envoi : N s » à chaque    
 *  réveil, ce qui prouve que la mémoire RTC fonctionne.
 *  
 *  Pour l'usage sur pile, remettez WAKE_INTERVAL_S 300UL (300 s) (ou 900 s) et  
 *  DEBUG_SERIAL 0    . 
 *
 * ==========================================================================================
 */

#ifndef ZIGBEE_MODE_ED
#error "Outils -> Zigbee Mode -> Zigbee ED"
#endif

#include "Zigbee.h"
#include "esp_sleep.h"                      // [NOUVEAU] deep sleep
#include "driver/gpio.h"                    // [NOUVEAU] maintien d'un GPIO pendant le sommeil (option RF)

#include <OneWireNg_CurrentPlatform.h>      // [IDEM V4]
#include <drivers/DSTherm.h>                // [IDEM V4] pilote DS18B20 de OneWireNg
#include <utils/Placeholder.h>              // [IDEM V4]

#include <math.h>

// ============================================================
// CONFIGURATION
// ============================================================

// [IDEM V4] 1 = messages sur le moniteur série. METTRE 0 POUR L'USAGE SUR PILE : les messages USB coûtent
// du temps d'éveil, et le port USB se déconnecte/reconnecte à chaque réveil.
#define DEBUG_SERIAL           1

// --- Broches --------------------------------------------------------------------------
#define DS18B20_PIN            2            // [IDEM V4] DATA du DS18B20 : D2 du XIAO = GPIO2
#define BOOT_BUTTON_GPIO       9            // [IDEM V4] bouton BOOT du XIAO

// --- Antenne et commutateur RF du XIAO ESP32C6 [IDEM V4] --------------------------------
//   GPIO3  (WIFI_ENABLE)     : LOW = commande du commutateur RF activée
//   GPIO14 (WIFI_ANT_CONFIG) : LOW = antenne céramique intégrée, HIGH = antenne externe (U.FL)
#define XIAO_RF_SWITCH_PIN     3
#define XIAO_ANT_SELECT_PIN    14
#define USE_EXTERNAL_ANTENNA   0
// [NOUVEAU] EXPÉRIMENTAL : 1 = GPIO3 à HIGH (commutateur RF coupé) maintenu pendant le deep sleep.
// À activer seulement si une mesure de courant montre un gain réel.
#define RF_SWITCH_OFF_IN_SLEEP 0

// --- Zigbee ---------------------------------------------------------------------------
#define TEMP_ENDPOINT          10           // [IDEM V4]
#define MODELE_ZIGBEE          "DS18B20-ZB" // [IDEM V4] modèle vu par Zigbee2MQTT (convertisseur de la V4)

// --- Rythme : réveil, envoi ------------------------------------------------------------
// [MODIF] MEASURE_INTERVAL_S de la V4 devient WAKE_INTERVAL_S (même valeur). Pour les PREMIERS ESSAIS,
// mettre 60UL pour voir les réveils plus vite.
#define WAKE_INTERVAL_S        60UL        // réveil et mesure toutes les 5 min
#define TEMP_DELTA_C           0.1f         // [MODIF] 0,1 → 0,5 : envoi si |T - T dernier envoi| >= 0,5 °C
#define MAX_SILENCE_S          3600UL       // [IDEM V4] envoi forcé au moins toutes les heures

// --- DS18B20 --------------------------------------------------------------------------
#define DS_READ_RETRIES        3            // [IDEM V4] tentatives de lecture par mesure
// [MODIF] 12 bits → 11 bits. Choix : DSTherm::RES_9_BIT, RES_10_BIT, RES_11_BIT ou RES_12_BIT
// (pas 0,5 / 0,25 / 0,125 / 0,0625 °C ; conversion 94 / 188 / 375 / 750 ms au maximum).
#define DS_RESOLUTION          DSTherm::RES_11_BIT

// --- Temps d'éveil Zigbee [NOUVEAU] ----------------------------------------------------
#define ZB_JOIN_TIMEOUT_FIRST_MS  60000UL   // 1er appairage ou réseau effacé : fenêtre large (valeur de la V4)
#define ZB_JOIN_TIMEOUT_WAKE_MS   10000UL   // réveils suivants : le réseau est connu, la connexion est rapide
#define ZB_AFTER_JOIN_MS          1000UL    // pause après la connexion avant d'émettre
#define ZB_TX_SETTLE_MS           500UL     // pause après l'envoi avant de couper la radio
#define ZB_INTERVIEW_AWAKE_MS     45000UL   // démarrage à froid : éveil supplémentaire pour l'interview

// --- Effacement du réseau avec BOOT ----------------------------------------------------
#define BOOT_WINDOW_MS         8000UL       // [IDEM V4] fenêtre après le démarrage à froid
#define BOOT_HOLD_START_MS     3000UL       // [IDEM V4] maintien de BOOT dans cette fenêtre
// [SUPPRIMÉ] BOOT_HOLD_RUN_MS : l'appui de 5 s en fonctionnement n'existe plus (l'appareil dort).

// --- Mesure de pile (optionnelle) [NOUVEAU] -------------------------------------------
// 0 = pas de mesure : la pile est déclarée avec des valeurs FIXES (100 %, 3,3 V) et Home Assistant affiche
//     toujours 100 %. La bibliothèque ne permet pas de déclarer une pile "inconnue".
// 1 = pont diviseur externe sur BATT_ADC_GPIO : niveau et tension réels, envoyés à chaque envoi.
#define BATTERY_MONITOR        0
#define BATT_ADC_GPIO          0            // sélection D0 / A0 du XIAO = GPIO0 (ADC)
#define BATT_DIVIDER           2.0f         // rapport du pont (2 résistances égales → 2,0)
#define BATT_EMPTY_MV          3000         // tension considérée comme 0 %   (à ajuster après une vraie décharge)
#define BATT_FULL_MV           4150         // tension considérée comme 100 % (Li-ion 18650)

// ============================================================
// LOG [IDEM V3]
// ============================================================

#if DEBUG_SERIAL
#define LOG(...) Serial.printf(__VA_ARGS__)
#else
#define LOG(...)
#endif

// ============================================================
// ONEWIRENG + DS18B20 [IDEM V4]
// ============================================================

// Bus 1-Wire sur la broche DS18B20_PIN. Le "true" active la résistance de rappel interne en plus de la
// résistance externe de 4,7 kΩ (qui reste nécessaire).
static OneWireNg_CurrentPlatform ow(DS18B20_PIN, true);

static DSTherm ds(ow);                      // pilote DS18B20 (conversion, lecture du scratchpad)

static Placeholder<DSTherm::Scratchpad> scrpd;   // reçoit les 9 octets lus dans la sonde

// ============================================================
// ZIGBEE [IDEM V4]
// ============================================================

ZigbeeTempSensor zbTemp(TEMP_ENDPOINT);

// ============================================================
// VARIABLES MÉMORISÉES PENDANT LE SOMMEIL [NOUVEAU]
// ============================================================
// RTC_DATA_ATTR : ces variables survivent au deep sleep (mémoire RTC). Elles sont PERDUES si
// l'alimentation est coupée (et remises à zéro par setup() lors d'un démarrage à froid).
// Elles remplacent lastSentTemp, lastSendMs et lastMeasureMs de la V3.

RTC_DATA_ATTR float    rtcLastSentTemp = NAN;   // dernière température ENVOYÉE (NAN = rien envoyé)
RTC_DATA_ATTR uint32_t rtcSecondsSince = 0;     // secondes écoulées depuis le dernier envoi réussi
RTC_DATA_ATTR uint32_t rtcLastSleepS   = 0;     // durée du dernier sommeil (pour compter le temps)
RTC_DATA_ATTR uint8_t  rtcFailCount    = 0;     // échecs d'envoi consécutifs (pour espacer les essais)
RTC_DATA_ATTR bool     rtcJoined       = false; // le réseau Zigbee a déjà été rejoint depuis le démarrage

// ============================================================
// LECTURE DS18B20 [IDEM V4]
// ============================================================
// Lit la température de la sonde. Retourne true et remplit "temperature" (°C) si la lecture est valide.
// Chaque tentative : conversion (convertTempAll attend la fin, 750 ms au plus), lecture du scratchpad avec
// contrôle du CRC (readScratchpadSingle), puis contrôle de plausibilité. Jusqu'à DS_READ_RETRIES essais.

bool readDS18B20(float &temperature)
{
    for (int essai = 1; essai <= DS_READ_RETRIES; essai++)
    {
        OneWireNg::ErrorCode ec = ds.convertTempAll();

        if (ec != OneWireNg::EC_SUCCESS)
        {
            LOG("[DS18B20] erreur convertTempAll : %d (essai %d/%d)\n", (int)ec, essai, DS_READ_RETRIES);
        }
        else
        {
            ec = ds.readScratchpadSingle(&scrpd, false);

            if (ec != OneWireNg::EC_SUCCESS)
            {
                LOG("[DS18B20] erreur readScratchpad : %d (essai %d/%d)\n", (int)ec, essai, DS_READ_RETRIES);
            }
            else
            {
                float t = scrpd->getTemp() / 1000.0f;

                // 85,00 C est la valeur de mise sous tension du DS18B20 : conversion non aboutie
                if (t >= -55.0f && t <= 125.0f && t != 85.0f)
                {
                    temperature = t;
                    return true;
                }

                LOG("[DS18B20] valeur rejetee : %.2f (essai %d/%d)\n", t, essai, DS_READ_RETRIES);
            }
        }

        delay(100);
    }

    return false;
}

// ============================================================
// PILE [NOUVEAU]
// ============================================================
// Tension de la pile en volts, mesurée sur le pont diviseur (moyenne de 8 lectures).
// Sans BATTERY_MONITOR : valeur fixe 3,3 V (aucune mesure réelle).

float readBatteryVolts()
{
#if BATTERY_MONITOR
    pinMode(BATT_ADC_GPIO, INPUT);

    uint32_t acc = 0;

    for (int i = 0; i < 8; i++)
        acc += analogReadMilliVolts(BATT_ADC_GPIO);

    return (acc / 8.0f / 1000.0f) * BATT_DIVIDER;
#else
    return 3.3f;
#endif
}

// Convertit une tension de pile (V) en pourcentage 0 à 100 entre BATT_EMPTY_MV et BATT_FULL_MV.
// Sans BATTERY_MONITOR : toujours 100.

uint8_t batteryPercent(float volts)
{
#if BATTERY_MONITOR
    float mv  = volts * 1000.0f;
    float pct = (mv - BATT_EMPTY_MV) * 100.0f / (float)(BATT_FULL_MV - BATT_EMPTY_MV);

    if (pct < 0.0f)
        pct = 0.0f;

    if (pct > 100.0f)
        pct = 100.0f;

    return (uint8_t)(pct + 0.5f);
#else
    (void)volts;

    return 100;
#endif
}

// ============================================================
// ALIMENTATION ZIGBEE [MODIF]
// ============================================================
// V3 : "secteur" ou pile à valeurs fixes selon USE_BATTERY_CLUSTER.
// V4 : toujours "pile" (voir M5). Valeurs mesurées si BATTERY_MONITOR, sinon fixes (100 %, 3,3 V).
// La tension est exprimée en unités de 100 mV (3,6 V → 36).

void configurePowerSource()
{
#if BATTERY_MONITOR
    float volts = readBatteryVolts();

    zbTemp.setPowerSource(ZB_POWER_SOURCE_BATTERY, batteryPercent(volts), (uint8_t)(volts * 10.0f + 0.5f));
#else
    zbTemp.setPowerSource(ZB_POWER_SOURCE_BATTERY, 100, 33);
#endif
}

// ============================================================
// DÉCISION D'ENVOI [MODIF]
// ============================================================
// V3 : shouldSend(t, nowMs) avec millis().  V4 : shouldSend(coldBoot, t) avec les variables RTC.
// Retourne true si la température doit être envoyée à Zigbee2MQTT.

bool shouldSend(bool coldBoot, float t)
{
    if (coldBoot)
        return true;                                    // démarrage à froid : on s'annonce tout de suite

    if (isnan(rtcLastSentTemp))
        return true;                                    // rien n'a encore été envoyé

    if (fabsf(t - rtcLastSentTemp) >= TEMP_DELTA_C)
        return true;                                    // la température a bougé depuis le dernier envoi

    if (rtcSecondsSince >= MAX_SILENCE_S)
        return true;                                    // "signe de vie" périodique

    return false;
}

// ============================================================
// EFFACEMENT DU RÉSEAU [IDEM V4]
// ============================================================
// Appelée UNIQUEMENT lors d'un démarrage à froid. Laisse BOOT_WINDOW_MS pour maintenir BOOT pendant
// BOOT_HOLD_START_MS. Retourne true si le réseau Zigbee mémorisé doit être effacé.
// (On ne teste pas BOOT à la mise sous tension : GPIO9 bas au reset = mode téléchargement.)

bool askEraseNetwork()
{
    pinMode(BOOT_BUTTON_GPIO, INPUT_PULLUP);

    LOG("\nMaintenir BOOT 3 secondes pendant 8 secondes pour effacer le reseau\n");

    uint32_t start = millis();

    bool pressed = false;
    uint32_t pressedSince = 0;

    while (millis() - start < BOOT_WINDOW_MS)
    {
        if (digitalRead(BOOT_BUTTON_GPIO) == LOW)
        {
            if (!pressed)
            {
                pressed = true;
                pressedSince = millis();
            }

            if (millis() - pressedSince >= BOOT_HOLD_START_MS)
                return true;
        }
        else
        {
            pressed = false;
        }

        delay(20);
    }

    return false;
}

// ============================================================
// ANTENNE XIAO ESP32C6 [IDEM V4]
// ============================================================
// À appeler AVANT d'allumer la radio : antenne céramique intégrée (ou externe si USE_EXTERNAL_ANTENNA).

void xiaoAntennaSetup()
{
    pinMode(XIAO_RF_SWITCH_PIN, OUTPUT);
    digitalWrite(XIAO_RF_SWITCH_PIN, LOW);

    pinMode(XIAO_ANT_SELECT_PIN, OUTPUT);
    digitalWrite(XIAO_ANT_SELECT_PIN, USE_EXTERNAL_ANTENNA ? HIGH : LOW);
}

// ============================================================
// DÉMARRAGE ZIGBEE [MODIF]
// ============================================================
// Déclare l'appareil, démarre la pile Zigbee et rejoint le réseau. Retourne true si connecté.
// V3 : toujours 60 s de délai, pas de pause ni de mémorisation.
// V4 : 60 s seulement au 1er appairage (ou réseau effacé), 10 s ensuite ; mémorise rtcJoined ; pause finale.

bool startZigbee(bool eraseNetwork)
{
    xiaoAntennaSetup();                         // [IDEM V4] avant d'allumer la radio (donc avant role())

    // [CORE 4.0.0] role() doit être le TOUT PREMIER appel Zigbee : il initialise la pile avec le rôle
    // "End Device" (timeout enfant 64 min, keep-alive 3000 ms) et efface le réseau mémorisé si demandé.
    esp_zigbee_device_config_t cfg = ZIGBEE_DEFAULT_ED_CONFIG();

    if (!Zigbee.role(&cfg, eraseNetwork))
    {
        LOG("[Zigbee] echec de Zigbee.role()\n");

        return false;
    }

    // Déclaration de l'appareil [IDEM V4] : après role(), avant begin()
    zbTemp.setManufacturerAndModel(
        "Seeed Studio",
        MODELE_ZIGBEE
    );

    zbTemp.setMinMaxValue(-55.0f, 125.0f);      // plage du DS18B20

    zbTemp.setTolerance(0.5f);                  // précision du DS18B20 : ±0,5 °C

    configurePowerSource();                     // [MODIF] pile (voir M5)

    Zigbee.addEndpoint(&zbTemp);                // avant begin()

    // [MODIF] délai maximal de connexion : large au 1er appairage, court ensuite
    uint32_t joinTimeoutMs = (rtcJoined && !eraseNetwork) ? ZB_JOIN_TIMEOUT_WAKE_MS : ZB_JOIN_TIMEOUT_FIRST_MS;

    Zigbee.setTimeout(joinTimeoutMs);

    LOG("[Zigbee] demarrage%s (delai max %lu s)...\n", eraseNetwork ? " avec EFFACEMENT du reseau" : "",
        (unsigned long)(joinTimeoutMs / 1000UL));

    // [CORE 4.0.0] begin() n'a plus d'argument : attache les endpoints, enregistre l'appareil, démarre la pile
    if (!Zigbee.begin())
        return false;

    uint32_t start = millis();

    while (!Zigbee.connected())
    {
        if (millis() - start > joinTimeoutMs)
            return false;

        delay(100);
    }

    rtcJoined = true;                           // [NOUVEAU] les prochains réveils utiliseront le délai court

    LOG("[Zigbee] connecte\n");

    delay(ZB_AFTER_JOIN_MS);                    // [NOUVEAU] laisse la liaison avec le parent se stabiliser

    return true;
}

// ============================================================
// ENVOI [MODIF]
// ============================================================
// Envoie la température (et la pile si BATTERY_MONITOR), puis attend le départ des trames.
// V3 : mémorisait lastSentTemp / lastSendMs.  V4 : les variables RTC sont mises à jour par setup().

void sendTemperature(float t)
{
    LOG("[Zigbee] envoi %.2f °C\n", t);

    zbTemp.setTemperature(t);

    zbTemp.report();                            // envoie la température (cluster 0x0402)

#if BATTERY_MONITOR
    float volts = readBatteryVolts();           // [NOUVEAU] niveau et tension réels de la pile

    zbTemp.setBatteryPercentage(batteryPercent(volts));
    zbTemp.setBatteryVoltage((uint8_t)(volts * 10.0f + 0.5f));
    zbTemp.reportBatteryPercentage();

    LOG("[Pile] %.2f V (%u %%)\n", volts, (unsigned)batteryPercent(volts));
#endif

    delay(ZB_TX_SETTLE_MS);                     // [NOUVEAU] laisse partir les trames avant de couper la radio
}

// ============================================================
// MISE EN VEILLE [NOUVEAU]
// ============================================================
// Programme le réveil par minuteur dans "seconds" secondes et entre en deep sleep. Ne revient jamais :
// au réveil, le programme repart du début de setup().
// Remarque : pas d'attribut [[noreturn]] ici, car Arduino génère lui-même un prototype sans cet attribut
// et le compilateur refuserait la définition.
/*
Modification suite à erreur de compilation au passage à 1 de RF_SWITCH_OFF_IN_SLEEP .
Ces appels sont dans un bloc #if RF_SWITCH_OFF_IN_SLEEP. Cette option est à 0 par défaut (ligne 1), 
donc le compilateur ignorait ces lignes et le fichier compilait normalement. 
L’erreur n’apparaissait qu’en passant l’option à 1.

Pendant le sommeil profond, le niveau d’un GPIO n’est pas conservé tout seul. Pour le « geler », 
le code utilisait deux fonctions d’ESP-IDF :

gpio_hold_en(broche) : fige le niveau de cette broche ;
gpio_deep_sleep_hold_en() : active le maintien pendant le deep sleep.

gpio_deep_sleep_hold_en() est nécessaire sur certaines puces (ESP32, S2, C3, S3, C2), mais pas sur l’ESP32-C6 : 
l’en-tête gpio.h de votre Core ne la déclare pas quand la puce sait déjà conserver une broche pendant le sommeil 
(condition SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP). 
Sur le C6, gpio_hold_en() suffit. Le compilateur répondait donc 'gpio_deep_sleep_hold_en' was not declared in this scope.

cette erreur se retrouve aussi dans la routine de dégel.
*/

void goToSleep(uint32_t seconds)
{
    rtcLastSleepS = seconds;                    // pour compter le temps écoulé au prochain réveil

    LOG("[Veille] %lu s\n", (unsigned long)seconds);

#if DEBUG_SERIAL
    Serial.flush();
#endif

#if RF_SWITCH_OFF_IN_SLEEP
    pinMode(XIAO_RF_SWITCH_PIN, OUTPUT);
    digitalWrite(XIAO_RF_SWITCH_PIN, HIGH);                 // coupe le commutateur RF (à valider par une mesure)
    gpio_hold_en((gpio_num_t)XIAO_RF_SWITCH_PIN);           // garde ce niveau pendant le deep sleep
#if !SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP
    gpio_deep_sleep_hold_en();
#endif   // sur ESP32-C6, gpio_hold_en() suffit pour garder le niveau en deep sleep
#endif

    esp_sleep_enable_timer_wakeup((uint64_t)seconds * 1000000ULL);

    esp_deep_sleep_start();

    while (true)
    {
    }                                           // jamais atteint
}

// ============================================================
// SETUP : UN CYCLE COMPLET À CHAQUE RÉVEIL [MODIF]
// ============================================================

void setup()
{
#if RF_SWITCH_OFF_IN_SLEEP
    gpio_hold_dis((gpio_num_t)XIAO_RF_SWITCH_PIN);          // [NOUVEAU] libère le maintien appliqué avant le sommeil
#if !SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP
    gpio_deep_sleep_hold_dis();    // pas besoin sur ESP32C6
#endif   // sur ESP32C6, gpio_hold_en() suffit pour garder le niveau en deep sleep
#endif

#if DEBUG_SERIAL
    Serial.begin(115200);

    delay(300);                                 // [MODIF] 1000 ms dans la V3
#endif

    // [NOUVEAU] Réveil par le minuteur = cycle normal. Tout autre cas = démarrage à froid
    // (mise sous tension, bouton RESET, téléversement) : on repart de zéro.
    bool coldBoot = (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_TIMER);

    if (coldBoot)
    {
        rtcLastSentTemp = NAN;
        rtcSecondsSince = 0;
        rtcLastSleepS   = 0;
        rtcFailCount    = 0;
        rtcJoined       = false;
    }
    else
    {
        rtcSecondsSince += rtcLastSleepS;       // on ajoute le temps passé à dormir
    }

    LOG("\n");
    LOG("=====================================\n");
    LOG(" XIAO ESP32-C6  DS18B20 -> Zigbee\n");
    LOG(" VERSION AVEC VEILLE (V4_2)\n");
    LOG(" Core ESP32 4.0.0  OneWireNg 0.14.1\n");
    LOG("=====================================\n");
    LOG("[Reveil] %s | depuis dernier envoi : %lu s\n", coldBoot ? "demarrage a froid" : "minuteur",
        (unsigned long)rtcSecondsSince);

#if (CONFIG_MAX_SEARCH_FILTERS > 0)
    ds.filterSupportedSlaves();
#endif

    // [MODIF] Résolution DS_RESOLUTION (11 bits ; 12 bits dans la V3). Écrite dans la RAM de la sonde, sans
    // effet sur son EEPROM. Refaite à chaque réveil : coût négligeable et robuste à une coupure de la sonde.
    OneWireNg::ErrorCode ecRes = ds.writeScratchpadAll(0, 0, DS_RESOLUTION);

    if (ecRes != OneWireNg::EC_SUCCESS)
    {
        LOG("[DS18B20] sonde non trouvee ou non configurable : %d\n", (int)ecRes);
    }

    // [IDEM V4, mais seulement au démarrage à froid] fenêtre d'effacement du réseau avec BOOT
    bool eraseNetwork = false;

    if (coldBoot)
        eraseNetwork = askEraseNetwork();

    // 1) MESURE (radio éteinte)
    float t = NAN;

    bool ok = readDS18B20(t);

    if (ok)
    {
        LOG("[DS18B20] %.3f °C\n", t);
    }
    else
    {
        LOG("[DS18B20] erreur lecture\n");
    }

    // 2) DÉCISION : envoyer ? (M12 : on démarre aussi Zigbee si l'effacement du réseau est demandé)
    bool wantSend = ok && shouldSend(coldBoot, t);

    if (wantSend || eraseNetwork)
    {
        if (wantSend)
        {
            LOG("[Decision] envoi (ecart %.2f C, %lu s depuis le dernier envoi)\n",
                isnan(rtcLastSentTemp) ? 0.0f : fabsf(t - rtcLastSentTemp), (unsigned long)rtcSecondsSince);
        }

        // 3) ZIGBEE : connexion puis envoi
        if (startZigbee(eraseNetwork))
        {
            if (wantSend)
            {
                sendTemperature(t);

                rtcLastSentTemp = t;            // mémorise la valeur ENVOYÉE
                rtcSecondsSince = 0;
            }

            rtcFailCount = 0;

            // [NOUVEAU] Démarrage à froid : reste éveillé pour que Zigbee2MQTT termine l'interview
            if (coldBoot)
            {
                LOG("[Zigbee] interview du coordinateur : reste eveille %lu s\n", (unsigned long)(ZB_INTERVIEW_AWAKE_MS / 1000UL));

                delay(ZB_INTERVIEW_AWAKE_MS);
            }
        }
        else
        {
            LOG("Impossible de rejoindre le reseau Zigbee\n");     // V3 : ESP.restart() ; V4 : on dort et on réessaie

            if (rtcFailCount < 250)
                rtcFailCount++;
        }
    }
    else if (ok)
    {
        LOG("[Decision] rien a envoyer\n");
    }

    // 4) VEILLE. Après des échecs, on espace les essais pour ne pas vider la pile (×2 … ×6, 30 min au plus)
    uint32_t multiplicateur = 1 + (rtcFailCount > 5 ? 5 : rtcFailCount);

    goToSleep(WAKE_INTERVAL_S * multiplicateur);
}

// ============================================================
// LOOP [MODIF]
// ============================================================
// Jamais exécutée : setup() se termine toujours par goToSleep(). V3 : mesure et envoi périodiques ici.

void loop()
{
}
