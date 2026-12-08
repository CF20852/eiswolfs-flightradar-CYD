#include "wifi_portal.h"
#include "wifi_manager.h"
#include "net_task.h"
#include "web_export_server.h"
#include "settings_store.h"
#include "menu_screen.h"
#include "touch_input.h"
#include "menu_stars.h"
#include "ui_theme.h"
#include "config.h"
#include "i18n.h"
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>

namespace WifiPortal {

namespace {
    // 192.168.4.1 ist die Standard-Adresse eines ESP32-Access-Points und die
    // Adresse, die auf dem Display angezeigt wird.
    const IPAddress AP_IP(192, 168, 4, 1);
    const IPAddress AP_NETMASK(255, 255, 255, 0);
    constexpr const char* AP_URL = "http://192.168.4.1";

    constexpr uint8_t MAX_NETWORKS = 20;
    constexpr unsigned int SSID_MAX_CHARS = 32;
    constexpr unsigned int PASS_MAX_CHARS = 63;     // WPA2-Passphrase, siehe NetworkEntry::pass in wifi_manager.cpp
    constexpr unsigned int PASS_MIN_CHARS = 8;
    constexpr unsigned int ADDRESS_MAX_CHARS = 120;
    constexpr unsigned int KEY_MAX_CHARS = Config::FLYITALY_KEY_MAX_LEN;

    // Wartezeit zwischen der "Gespeichert"-Antwort an das Handy und dem
    // Abschalten des Access Points - sonst kommt die Bestaetigungsseite
    // auf dem Handy nie an.
    constexpr uint32_t RESPONSE_GRACE_MS = 1500;

    struct NetworkInfo {
        String ssid;
        int32_t rssi;
    };
    NetworkInfo networks[MAX_NETWORKS];
    uint8_t networkCount = 0;

    // Werte des Formulars - bleiben nach einem fehlgeschlagenen
    // Verbindungsversuch erhalten, damit nicht alles neu getippt werden muss.
    struct FormState {
        String ssid;
        String password;
        String address;
        String apiKey;     // FlyItalyADSB-API-Schluessel (optional)
        bool hidden;
        const char* error;
        FormState() : hidden(false), error(nullptr) {}
    };

    String pendingAddress;

    struct Rect {
        int16_t x, y, w, h;
        bool contains(int16_t px, int16_t py) const {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

    void drawButton(TFT_eSPI& tft, const Rect& r, const String& label, bool danger = false) {
        uint16_t accent = danger ? TFT_RED : UiTheme::accentColor(tft);
        tft.fillRoundRect(r.x, r.y, r.w, r.h, 4, TFT_BLACK);
        tft.drawRoundRect(r.x, r.y, r.w, r.h, 4, accent);
        tft.setTextDatum(MC_DATUM);
        tft.setTextColor(accent, TFT_BLACK);
        tft.drawString(label, r.x + r.w / 2, r.y + r.h / 2);
        tft.setTextDatum(TL_DATUM);
    }

    // Lokale Kopie (siehe Konvention in location_presets_screen.cpp - jeder
    // Screen haelt seine eigenen kleinen Helfer). draw=false misst nur.
    int16_t layoutWrapped(TFT_eSPI& tft, int16_t x, int16_t startY, int16_t maxWidth,
                          int16_t lineHeight, const String& text, bool draw) {
        int16_t y = startY;
        int32_t start = 0;
        int32_t len = text.length();
        while (start < len) {
            while (start < len && text[start] == ' ') start++;
            if (start >= len) break;
            String line = text.substring(start, len);
            while (tft.textWidth(line) > maxWidth) {
                int32_t lastSpace = line.lastIndexOf(' ');
                if (lastSpace <= 0) break;
                line = line.substring(0, lastSpace);
            }
            if (draw) {
                tft.setCursor(x, y);
                tft.print(line);
            }
            y += lineHeight;
            start += line.length();
        }
        return y;
    }

    // ---- WLAN-Scan ----

    // Blockierender Scan (ca. 2-3 s), Ergebnis nach Signalstaerke sortiert
    // und nach SSID dedupliziert (Mesh-/Repeater-Netze erscheinen sonst
    // mehrfach). Versteckte Netze (leere SSID) werden ausgelassen - dafuer
    // gibt es auf der Seite "Anderes / verstecktes Netzwerk".
    void scanNetworks() {
        networkCount = 0;
        int16_t n = WiFi.scanNetworks();
        for (int16_t i = 0; i < n; i++) {
            String ssid = WiFi.SSID((uint8_t)i);
            if (ssid.length() == 0) continue;
            int32_t rssi = WiFi.RSSI((uint8_t)i);

            int found = -1;
            for (uint8_t j = 0; j < networkCount; j++) {
                if (networks[j].ssid == ssid) { found = j; break; }
            }
            if (found >= 0) {
                if (rssi > networks[found].rssi) networks[found].rssi = rssi;
                continue;
            }
            if (networkCount < MAX_NETWORKS) {
                networks[networkCount].ssid = ssid;
                networks[networkCount].rssi = rssi;
                networkCount++;
            } else {
                uint8_t weakest = 0;
                for (uint8_t j = 1; j < MAX_NETWORKS; j++) {
                    if (networks[j].rssi < networks[weakest].rssi) weakest = j;
                }
                if (rssi > networks[weakest].rssi) {
                    networks[weakest].ssid = ssid;
                    networks[weakest].rssi = rssi;
                }
            }
        }
        WiFi.scanDelete();

        for (uint8_t i = 1; i < networkCount; i++) {
            NetworkInfo key = networks[i];
            int j = (int)i - 1;
            while (j >= 0 && networks[j].rssi < key.rssi) {
                networks[j + 1] = networks[j];
                j--;
            }
            networks[j + 1] = key;
        }
        Serial.printf("[WifiPortal] %u Netzwerke gefunden\n", (unsigned)networkCount);
    }

    // ---- Webseite ----

    String htmlEscape(const String& s) {
        String out;
        out.reserve(s.length() + 8);
        for (unsigned int i = 0; i < s.length(); i++) {
            char c = s[i];
            switch (c) {
                case '&':  out += "&amp;"; break;
                case '<':  out += "&lt;"; break;
                case '>':  out += "&gt;"; break;
                case '"':  out += "&quot;"; break;
                case '\'': out += "&#39;"; break;
                default:   out += c;
            }
        }
        return out;
    }

    String tr(StringId id) {
        return htmlEscape(String(I18n::t(id)));
    }

    const char* PAGE_STYLE =
        "<style>"
        "body{font-family:system-ui,-apple-system,sans-serif;background:#050d05;color:#d8f0d8;margin:0;padding:16px}"
        "main{max-width:440px;margin:auto}"
        "h1{color:#4f4;font-size:1.35em;margin:.2em 0 .9em}"
        "label{display:block;margin:16px 0 5px;font-weight:600}"
        "input,select,button{width:100%;box-sizing:border-box;font-size:1.05em;padding:10px;"
        "border-radius:8px;border:1px solid #2a6a2a;background:#0c1d0c;color:#efffef}"
        "button{background:#1b7a1b;border:0;margin-top:22px;font-weight:700;color:#fff}"
        ".hint{color:#8fae8f;font-size:.9em;margin:6px 0}"
        ".err{background:#5a1500;color:#ffd9c0;padding:10px;border-radius:8px}"
        ".note{background:#12301a;padding:12px;border-radius:8px;line-height:1.4}"
        ".chk{display:flex;align-items:center;gap:8px;font-weight:400;margin-top:8px}"
        ".chk input{width:auto}"
        "a{color:#6f6}"
        "</style>";

    String pageStart() {
        String h;
        h.reserve(6500);
        h += "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
             "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
             "<title>";
        h += tr(StringId::WEB_SETUP_TITLE);
        h += "</title>";
        h += PAGE_STYLE;
        h += "</head><body><main><h1>";
        h += tr(StringId::WEB_SETUP_TITLE);
        h += "</h1>";
        return h;
    }

    // Signalstaerke als kleine Balkenanzeige in der Netzwerkliste
    const char* signalBars(int32_t rssi) {
        if (rssi > -60) return "\xE2\x96\x82\xE2\x96\x84\xE2\x96\x86\xE2\x96\x88";  // 4 Balken
        if (rssi > -70) return "\xE2\x96\x82\xE2\x96\x84\xE2\x96\x86";
        if (rssi > -80) return "\xE2\x96\x82\xE2\x96\x84";
        return "\xE2\x96\x82";
    }

    String buildFormPage(const FormState& f) {
        String h = pageStart();
        if (f.error) {
            h += "<p class=err>";
            h += htmlEscape(String(f.error));
            h += "</p>";
        }
        h += "<form method=post action=/save>";

        // Netzwerkliste
        h += "<label for=ssid_sel>";
        h += tr(StringId::WEB_SETUP_NETWORK_LABEL);
        h += "</label><select id=ssid_sel name=ssid_sel>";
        bool inList = false;
        if (f.ssid.length() == 0) {
            h += "<option value=\"\">";
            h += tr(StringId::WEB_SETUP_CHOOSE_NETWORK);
            h += "</option>";
        }
        for (uint8_t i = 0; i < networkCount; i++) {
            bool sel = !f.hidden && networks[i].ssid == f.ssid;
            if (sel) inList = true;
            String esc = htmlEscape(networks[i].ssid);
            h += "<option value=\"";
            h += esc;
            h += "\"";
            if (sel) h += " selected";
            h += ">";
            h += esc;
            h += "  ";
            h += signalBars(networks[i].rssi);
            h += "</option>";
        }
        bool other = f.hidden || (f.ssid.length() > 0 && !inList);
        h += "<option value=__other";
        if (other) h += " selected";
        h += ">";
        h += tr(StringId::WEB_SETUP_OTHER_NETWORK);
        h += "</option></select>";
        h += "<input id=ssid_other name=ssid_other maxlength=32 autocomplete=off autocapitalize=none placeholder=\"";
        h += tr(StringId::WEB_SETUP_NETWORK_NAME);
        h += "\" value=\"";
        if (other) h += htmlEscape(f.ssid);
        h += "\">";
        h += "<p class=hint>";
        h += tr(StringId::WEB_SETUP_24GHZ_HINT);
        h += " <a href=/scan>";
        h += tr(StringId::WEB_SETUP_RESCAN);
        h += "</a></p>";

        // Passwort
        h += "<label for=pass>";
        h += tr(StringId::WEB_SETUP_PASSWORD_LABEL);
        h += "</label><input id=pass name=pass type=password maxlength=63 autocomplete=off autocapitalize=none value=\"";
        h += htmlEscape(f.password);
        h += "\"><label class=chk><input type=checkbox onclick=\"pass.type=this.checked?'text':'password'\">";
        h += tr(StringId::WEB_SETUP_SHOW_PASSWORD);
        h += "</label>";

        // Adresse (optional) - wird erst nach dem Verbinden geokodiert
        h += "<label for=address>";
        h += tr(StringId::WEB_SETUP_ADDRESS_LABEL);
        h += "</label><input id=address name=address maxlength=120 autocomplete=street-address value=\"";
        h += htmlEscape(f.address);
        h += "\"><p class=hint>";
        h += tr(StringId::WEB_SETUP_ADDRESS_HINT);
        h += "</p>";

        // FlyItalyADSB-API-Schluessel (optional) - hier statt am Display,
        // damit er per Kopieren/Einfuegen uebernommen werden kann.
        h += "<label for=flyitaly_key>";
        h += tr(StringId::WEB_SETUP_FLYITALY_LABEL);
        h += "</label><input id=flyitaly_key name=flyitaly_key maxlength=127 autocomplete=off "
             "autocapitalize=none autocorrect=off spellcheck=false";
        if (f.apiKey.length() == 0 && SettingsStore::flyItalyApiKey().length() > 0) {
            h += " placeholder=\"";
            h += tr(StringId::WEB_SETUP_FLYITALY_KEEP);
            h += "\"";
        }
        h += " value=\"";
        h += htmlEscape(f.apiKey);
        h += "\"><p class=hint>";
        h += tr(StringId::WEB_SETUP_FLYITALY_HINT);
        h += "</p>";

        h += "<button type=submit>";
        h += tr(StringId::WEB_SETUP_SAVE_BTN);
        h += "</button></form>";

        // Freitextfeld fuer versteckte Netze nur bei Bedarf einblenden
        h += "<script>var s=document.getElementById('ssid_sel'),o=document.getElementById('ssid_other');"
             "function t(){o.style.display=s.value=='__other'?'block':'none';}s.onchange=t;t();</script>";
        h += "</main></body></html>";
        return h;
    }

    String buildSavedPage() {
        String h = pageStart();
        h += "<h2>";
        h += tr(StringId::WEB_SETUP_SAVED_TITLE);
        h += "</h2><p class=note>";
        h += tr(StringId::WEB_SETUP_SAVED_BODY);
        h += "</p></main></body></html>";
        return h;
    }

    // ---- Display ----

    // Text-Block (Schritt 1, AP-Name, Schritt 2, URL). Gibt die y-Position
    // der naechsten (nicht mehr belegten) Grundlinie zurueck.
    int16_t layoutBody(TFT_eSPI& tft, int16_t y, int16_t lineH, const char* apName, bool draw) {
        constexpr int16_t X = 10;
        constexpr int16_t MAX_W = Config::SCREEN_WIDTH - 20;
        uint16_t accent = UiTheme::accentColor(tft);

        tft.setTextColor(TFT_WHITE, TFT_BLACK);
        y = layoutWrapped(tft, X, y, MAX_W, lineH, I18n::t(StringId::WIFI_PORTAL_STEP1), draw);
        y += 4;
        if (draw) {
            tft.setTextColor(accent, TFT_BLACK);
            tft.setCursor(X, y);
            tft.print(apName);
        }
        y += lineH + 8;

        tft.setTextColor(TFT_WHITE, TFT_BLACK);
        y = layoutWrapped(tft, X, y, MAX_W, lineH, I18n::t(StringId::WIFI_PORTAL_STEP2), draw);
        y += 4;
        if (draw) {
            tft.setTextColor(accent, TFT_BLACK);
            tft.setCursor(X, y);
            tft.print(AP_URL);
        }
        y += lineH;
        return y;
    }

    void drawPortalScreen(TFT_eSPI& tft, const char* apName, Rect& onScreenBtn, Rect& cancelBtn) {
        MenuStars::reset();
        tft.fillScreen(TFT_BLACK);
        tft.setTextSize(1);
        tft.setTextDatum(TL_DATUM);

        constexpr int16_t X = 10;
        constexpr int16_t MAX_W = Config::SCREEN_WIDTH - 20;
        constexpr int16_t TITLE_Y = 14;
        constexpr int16_t TITLE_LINE_H = 16;
        constexpr int16_t BTN_H = 40;
        constexpr int16_t BTN_GAP = 8;

        cancelBtn   = {X, (int16_t)(Config::SCREEN_HEIGHT - 10 - BTN_H), MAX_W, BTN_H};
        onScreenBtn = {X, (int16_t)(cancelBtn.y - BTN_GAP - BTN_H), MAX_W, BTN_H};

        // Titel ueber den gemeinsamen Umbruch-Mechanismus (CLAUDE.md-Pflicht)
        constexpr int MAX_TITLE_LINES = 2;
        String titleLines[MAX_TITLE_LINES];
        int titleCount = MenuScreen::layoutTitleLines(tft, I18n::t(StringId::WIFI_PORTAL_TITLE), MAX_W,
                                                      titleLines, MAX_TITLE_LINES);
        tft.setTextColor(UiTheme::accentColor(tft), TFT_BLACK);
        for (int i = 0; i < titleCount; i++) {
            tft.setCursor(X, (int16_t)(TITLE_Y + i * TITLE_LINE_H));
            tft.print(titleLines[i]);
        }

        // Textblock dynamisch einpassen: erst mit normaler Zeilenhoehe messen,
        // bei Bedarf (lange Uebersetzung) enger setzen, damit nichts unter
        // die Buttons laeuft. Grundlinien-verankerter Font: die letzte Zeile
        // reicht ca. 4 px unter ihre Grundlinie.
        int16_t bodyY = (int16_t)(TITLE_Y + titleCount * TITLE_LINE_H + 14);
        int16_t lineH = 18;
        while (lineH > 14) {
            int16_t next = layoutBody(tft, bodyY, lineH, apName, false);
            int16_t lastBaseline = (int16_t)(next - lineH);
            if (lastBaseline + 4 <= onScreenBtn.y - 6) break;
            lineH--;
        }
        layoutBody(tft, bodyY, lineH, apName, true);

        drawButton(tft, onScreenBtn, I18n::t(StringId::WIFI_PORTAL_ON_SCREEN_BTN));
        drawButton(tft, cancelBtn, I18n::t(StringId::CANCEL), true);
    }

    void drawStatus(TFT_eSPI& tft, StringId msg, uint16_t color, const String& detail) {
        MenuStars::reset();
        tft.fillScreen(TFT_BLACK);
        tft.setTextSize(1);
        tft.setTextColor(color, TFT_BLACK);
        int16_t y = layoutWrapped(tft, 10, 14, (int16_t)(Config::SCREEN_WIDTH - 20), 18, I18n::t(msg), true);
        if (detail.length() > 0) {
            tft.setTextColor(TFT_WHITE, TFT_BLACK);
            layoutWrapped(tft, 10, (int16_t)(y + 4), (int16_t)(Config::SCREEN_WIDTH - 20), 18, detail, true);
        }
    }

    // Zugangsdaten speichern - ein bereits gespeicherter Eintrag mit
    // derselben SSID wird ersetzt (z.B. neues Passwort), statt doppelt
    // angelegt zu werden.
    void saveNetwork(const FormState& f) {
        for (uint8_t i = 0; i < WifiMgr::networkCount(); i++) {
            if (WifiMgr::networkSsid(i) == f.ssid) {
                WifiMgr::removeNetwork(i);
                break;
            }
        }
        if (!WifiMgr::addNetwork(f.ssid.c_str(), f.password.c_str(), f.hidden)) {
            Serial.println("[WifiPortal] Netzwerk nicht gespeichert (Liste voll)");
        }
    }

    void drawScanning(TFT_eSPI& tft) {
        MenuStars::reset();
        tft.fillScreen(TFT_BLACK);
        tft.setTextSize(1);
        tft.setTextColor(UiTheme::accentColor(tft), TFT_BLACK);
        tft.setCursor(10, 14);
        tft.println(I18n::t(StringId::WIFI_SCANNING));
    }

    Result runSession(TFT_eSPI& tft) {
        FormState form;

        while (true) {
            // ---- Access Point + Einrichtungsseite starten ----
            drawScanning(tft);
            WiFi.mode(WIFI_AP_STA);
            uint8_t mac[6] = {0};
            WiFi.macAddress(mac);
            char apName[24];
            snprintf(apName, sizeof(apName), "Flightradar-%02X%02X", mac[4], mac[5]);

            scanNetworks();
            WiFi.softAPConfig(AP_IP, AP_IP, AP_NETMASK);
            WiFi.softAP(apName);
            delay(100);
            Serial.printf("[WifiPortal] Access Point \"%s\", Einrichtung unter %s\n", apName, AP_URL);

            // Jeder DNS-Name zeigt auf uns (Captive Portal) - so oeffnet das
            // Handy die Einrichtungsseite nach dem Verbinden von selbst.
            DNSServer dns;
            dns.setErrorReplyCode(DNSReplyCode::NoError);
            dns.start(53, "*", AP_IP);

            WebServer server(80);
            bool submitted = false;
            uint32_t submittedAt = 0;

            server.on("/", HTTP_GET, [&]() {
                server.send(200, "text/html", buildFormPage(form));
            });

            server.on("/scan", HTTP_GET, [&]() {
                scanNetworks();
                server.sendHeader("Location", "/", true);
                server.send(302, "text/plain", "");
            });

            server.on("/save", HTTP_POST, [&]() {
                if (submitted) {
                    server.send(200, "text/html", buildSavedPage());
                    return;
                }
                FormState f;
                f.ssid = server.arg("ssid_sel");
                if (f.ssid == "__other") {
                    f.ssid = server.arg("ssid_other");
                    f.ssid.trim();
                    f.hidden = true;
                }
                if (f.ssid.length() > SSID_MAX_CHARS) f.ssid = f.ssid.substring(0, SSID_MAX_CHARS);
                f.password = server.arg("pass");
                if (f.password.length() > PASS_MAX_CHARS) f.password = f.password.substring(0, PASS_MAX_CHARS);
                f.address = server.arg("address");
                f.address.trim();
                if (f.address.length() > ADDRESS_MAX_CHARS) f.address = f.address.substring(0, ADDRESS_MAX_CHARS);
                // Schluessel: nur druckbare Zeichen ohne Leerzeichen (er landet
                // als "flyitaly_key=..."-Zeile in config.txt).
                String rawKey = server.arg("flyitaly_key");
                for (unsigned int i = 0; i < rawKey.length() && f.apiKey.length() < KEY_MAX_CHARS; i++) {
                    char c = rawKey[i];
                    if (c > ' ' && c != 0x7F) f.apiKey += c;
                }

                if (f.ssid.length() == 0) {
                    f.error = I18n::t(StringId::WEB_SETUP_ERR_NO_NETWORK);
                } else if (f.password.length() > 0 && f.password.length() < PASS_MIN_CHARS) {
                    f.error = I18n::t(StringId::WEB_SETUP_ERR_PASSWORD);
                }
                form = f;
                if (f.error) {
                    server.send(200, "text/html", buildFormPage(form));
                    return;
                }
                server.send(200, "text/html", buildSavedPage());
                submitted = true;
                submittedAt = millis();
            });

            // Captive-Portal-Erkennung der Betriebssysteme (Android
            // /generate_204, Apple /hotspot-detect.html, Windows
            // /connecttest.txt, ...) und alles andere: zur Einrichtungsseite.
            server.onNotFound([&]() {
                server.sendHeader("Location", String(AP_URL) + "/", true);
                server.send(302, "text/plain", "");
            });

            server.begin();

            Rect onScreenBtn = {0, 0, 0, 0};
            Rect cancelBtn = {0, 0, 0, 0};
            drawPortalScreen(tft, apName, onScreenBtn, cancelBtn);

            bool leave = false;
            Result leaveResult = Result::Cancelled;
            while (true) {
                dns.processNextRequest();
                server.handleClient();

                if (submitted && millis() - submittedAt >= RESPONSE_GRACE_MS) break;

                TouchInput::Point tap;
                if (!submitted && TouchInput::wasTapped(tap)) {
                    if (onScreenBtn.contains(tap.x, tap.y)) {
                        leave = true;
                        leaveResult = Result::UseTouchscreen;
                        break;
                    }
                    if (cancelBtn.contains(tap.x, tap.y)) {
                        leave = true;
                        leaveResult = Result::Cancelled;
                        break;
                    }
                }
                MenuStars::update(tft);
                delay(2);
            }

            server.stop();
            dns.stop();
            WiFi.softAPdisconnect(true);

            if (leave) {
                WiFi.mode(WIFI_STA);
                return leaveResult;
            }

            // ---- Mit dem eingegebenen Netzwerk verbinden ----
            drawStatus(tft, StringId::WIFI_CONNECTING, UiTheme::accentColor(tft), form.ssid);
            WifiMgr::connectTo(form.ssid.c_str(), form.password.c_str());
            while (WifiMgr::getState() == WifiMgr::State::Connecting) {
                WifiMgr::update();
                MenuStars::update(tft);
                delay(100);
            }

            if (WifiMgr::getState() == WifiMgr::State::Connected) {
                saveNetwork(form);
                pendingAddress = form.address;
                // Neuer API-Schluessel: speichern und FlyItalyADSB direkt als
                // Datenquelle waehlen (wer einen Schluessel eingibt, will ihn
                // nutzen). Leeres Feld laesst Schluessel und Quelle unveraendert.
                if (form.apiKey.length() > 0) {
                    SettingsStore::setFlyItalyApiKey(form.apiKey);
                    SettingsStore::setAdsbSourceIndex(Config::ADSB_SOURCE_FLYITALY);
                    Serial.println("[WifiPortal] FlyItalyADSB-Schluessel gespeichert, Datenquelle umgestellt");
                }
                drawStatus(tft, StringId::WIFI_CONNECTED_BANG, UiTheme::accentColor(tft), String());
                delay(900);
                return Result::Connected;
            }

            // Fehlgeschlagen: zurueck zur Einrichtungsseite, Eingaben bleiben
            // erhalten, Fehlermeldung oben auf der Seite.
            drawStatus(tft, StringId::WIFI_CONNECTION_FAILED, TFT_RED, form.ssid);
            delay(1500);
            form.error = I18n::t(StringId::WEB_SETUP_ERR_CONNECT);
        }
    }
}

Result run(TFT_eSPI& tft) {
    pendingAddress = String();

    // Sofort etwas anzeigen - pause() kann bis zu 16 s auf das Ende eines
    // laufenden ADS-B-Abrufs warten.
    drawScanning(tft);

    // Aus dem Menue heraus laufen NetTask (Core 0) und der Web-Export-Server
    // bereits. NetTask darf waehrenddessen nicht weiter mit WifiMgr::update()
    // oder ADS-B-Abfragen dazwischenfunken, und Port 80 muss frei sein. Beim
    // allerersten Start laeuft beides noch nicht - pause() kehrt dann sofort
    // zurueck, die WebExportServer-Aufrufe tun nichts.
    if (!NetTask::pause()) {
        Serial.println("[WifiPortal] NetTask nicht pausierbar - Einrichtung am Display");
        return Result::UseTouchscreen;
    }
    WebExportServer::suspendForSetupPortal();

    Result result = runSession(tft);

    WebExportServer::resumeAfterSetupPortal();
    NetTask::resume();
    return result;
}

String takePendingAddress() {
    String a = pendingAddress;
    pendingAddress = String();
    return a;
}

}
