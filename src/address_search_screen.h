#pragma once
#include <Arduino.h>
#include <TFT_eSPI.h>

namespace AddressSearchScreen {
    // Adresse eingeben (mit Sonderzeichen-Tastatur) -> per Nominatim
    // (OpenStreetMap) geokodieren -> Ergebnis bestaetigen -> Namen vergeben
    // -> als neuen Standort-Preset speichern. Gibt true zurueck, wenn ein
    // Preset hinzugefuegt wurde, false bei Abbruch durch den Nutzer.
    bool run(TFT_eSPI& tft);

    // Wie run(), aber mit bereits eingegebener Adresse (aus der WLAN-
    // Einrichtung per Smartphone, siehe wifi_portal.cpp) statt der
    // Bildschirmtastatur. Erkennt auch direkt eingegebene Koordinaten
    // ("48.137, 11.575"). Bestaetigung, Trefferauswahl und Namensvergabe
    // laufen wie gewohnt am Touchscreen. Leere Adresse = genau wie run().
    bool runWithAddress(TFT_eSPI& tft, const String& initialAddress);
}
