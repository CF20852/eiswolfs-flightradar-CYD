#pragma once
#include <Arduino.h>
#include <TFT_eSPI.h>

// WLAN-Einrichtung per Smartphone/Computer: Das Geraet startet einen
// offenen Access Point "Flightradar-XXXX" (XXXX = Ende der MAC-Adresse) mit
// einer Einrichtungsseite unter http://192.168.4.1 (Captive Portal - die
// meisten Handys oeffnen die Seite nach dem Verbinden von selbst). Dort
// werden WLAN-Netzwerk, Passwort und optional die eigene Adresse
// eingegeben. Die Adresse wird erst NACH dem Verbinden geokodiert (im
// Access-Point-Modus gibt es kein Internet), siehe takePendingAddress().
namespace WifiPortal {
    enum class Result {
        Connected,       // mit dem eingegebenen WLAN verbunden, Zugangsdaten gespeichert
        UseTouchscreen,  // Nutzer will die bisherige Einrichtung am Display
        Cancelled        // abgebrochen/uebersprungen
    };

    // Blockierend. Pausiert waehrenddessen NetTask und den Web-Export-Server
    // (Port 80), falls diese bereits laufen (Aufruf aus dem Menue), und
    // setzt beide danach fort.
    Result run(TFT_eSPI& tft);

    // Die auf der Einrichtungsseite eingegebene Adresse (leer, wenn keine
    // eingegeben wurde). Loescht den gemerkten Wert beim Abholen. Wird nur
    // nach erfolgreicher Verbindung gesetzt.
    String takePendingAddress();
}
