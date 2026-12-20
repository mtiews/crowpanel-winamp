# Touch-Winamp mit ESP32-P4: Einrichtung

19\. Dez. 2026 · @Marcel

## Projekt

Ziel ist ein Winamp-artiger Player mit Touch-Bedienung auf dem Elecrow CrowPanel Advance 5" (ESP32-P4 + ESP32-C6). Gebaut wird mit ESP-IDF und LVGL.

- **ESP32-P4:** Oberfläche, Audio-Dekodierung (MP3, AAC), SD-Karte
- **ESP32-C6:** WLAN für Radiostreams und Spotify
- **Quellen:** Internetradio, SD-Karte, später Spotify über cspot (Spotify Connect, braucht Premium)
- **Ausgabe:** zuerst die eingebauten Lautsprecher, später Bluetooth über einen zusätzlichen ESP32

## ESP-IDF installieren

Am einfachsten geht es über VS Code mit der Espressif-Erweiterung. Sie lädt ESP-IDF, Python, Git und den Compiler selbst herunter.

1. **VS Code** installieren (code.visualstudio.com).
2. In VS Code links auf **Erweiterungen** klicken, nach **ESP-IDF** suchen und die Erweiterung von Espressif installieren.
3. Der Einrichtungsassistent öffnet sich. **Express** wählen.
4. Als Version die **neueste stabile** nehmen, für den P4 mindestens **5.3**.
5. Installieren lassen. Das dauert eine Weile und lädt mehrere GB herunter.
6. Board per USB-C anschließen (der Anschluss mit UART). Wird es nicht als COM-Port erkannt: Treiber für den USB-Seriell-Chip nachinstallieren (meist CH340 oder CP210x).

Unter Linux vorher die Grundpakete installieren (git, python3, python3-venv, cmake, ninja). Unter Windows und macOS erledigt das der Assistent.

## Erster Test

Der erste Test zeigt, ob Werkzeug und Board zusammenspielen.

1. In VS Code über die ESP-IDF-Befehle ein Beispiel öffnen, etwa **hello\_world**.
2. Als Ziel **esp32p4** einstellen und den COM-Port des Boards wählen.
3. **Build, Flash und Monitor** starten. Im Monitor sollte “Hello world!” erscheinen.
4. Danach die Display-Demo von Elecrow holen: [GitHub-Repo zum CrowPanel Advance 5"](https://github.com/Elecrow-RD/-CrowPanel-Advanced-5inch-ESP32-P4-HMI-AI-Display-800x480-IPS-Touch-Screen). Die Beispiele dort zeigen Display und Touch.

## Grafikbibliothek

Für die Oberfläche wird LVGL genutzt. Sie ist auf dem ESP Standard und steckt schon in den Elecrow-Demos.

- **SquareLine Studio** oder **EEZ Studio:** Layout per Maus zusammenstellen, fertigen LVGL-Code exportieren
- Praktisch für einen Winamp-Look mit eigenen Grafiken und Skins

## Lautsprecher per USB-C (zuerst testen)

Der Bluetooth-Lautsprecher arbeitet am Rechner auch als USB-Soundkarte. Das kann der P4 direkt nutzen, dann entfällt der zusätzliche ESP32.

- Der P4 kann **USB-Host**. Espressif hat dafür die fertige Komponente **usb\_host\_uac** (USB Audio Class).
- Ablauf: MP3 oder Stream dekodieren, rohe Samples an usb\_host\_uac geben, der Lautsprecher spielt sie ab.
- Voraussetzung: Der Lautsprecher meldet sich am Rechner **ohne eigenen Treiber** als Soundkarte.
- **Strom:** Als USB-Host liefert ein Gerät normalerweise 5 V. Viele Bastelboards können am USB-Port nur Strom annehmen. Weil der Lautsprecher einen eigenen Akku hat, ist das hier wohl egal.
- **Ein Kabel für alles?** Der Lautsprecher hat eine Powerbank-Funktion. Ob er gleichzeitig Ton empfangen und das Board versorgen kann, ist unsicher und muss getestet werden.

**Test:** Board normal über sein eigenes Netzteil versorgen, Lautsprecher an den USB-2.0-Port stecken und prüfen, ob er als Soundkarte erkannt wird. Klappt das, ist der Bluetooth-Einkauf unten überflüssig.

## Einkaufsliste Bluetooth

Für den Bluetooth-Lautsprecher braucht es einen originalen ESP32, weil nur der klassisches Bluetooth (A2DP) kann. Der Funkmodul-Steckplatz des Boards hilft hier nicht: Elecrow bietet dafür nur ESP32-H2, nRF24, LoRa und WLAN HaLow an.

- [ ] ESP32 DevKitC oder Board mit **ESP32-WROOM-32** (keinen S3, C3 oder C6)
- [ ] Ein paar Dupont-Kabel (Buchse–Buchse) für die Verbindung über I2S an die GPIO-Leiste

## Fahrplan

1. ESP-IDF einrichten und hello\_world flashen
2. Display und Touch mit der Elecrow-Demo zum Laufen bringen
3. Erster Radiostream über die eingebauten Lautsprecher
4. Touch-Oberfläche im Winamp-Stil mit LVGL
5. Wiedergabe von der SD-Karte
6. Ausgabe auf den Lautsprecher: zuerst per USB-C testen, sonst Bluetooth über den zusätzlichen ESP32
7. Spotify über cspot

## Quellen

- [Elecrow GitHub: CrowPanel Advance 5" ESP32-P4](https://github.com/Elecrow-RD/-CrowPanel-Advanced-5inch-ESP32-P4-HMI-AI-Display-800x480-IPS-Touch-Screen)
