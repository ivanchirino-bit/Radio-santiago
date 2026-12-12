# Firmware: radio portátil Dial Santiago (ESP32-S3)

Sketch de la radio híbrida FM + Internet que corre en la placa. La web (`index.html`) no depende de esto.

## Hardware
- ESP32-S3 N16R8
- Amplificador MAX98357: BCLK 15, LRC 16, DIN 17
- Pantalla ST7789 240x240: SCL 12, SDA 11, DC 9, CS 10, RST 14, BLK 21
- Opcional FM: RDA5807M (SDA 1, SCL 2) + PCM1808 (OUT 18, SCK 47)

## Arduino IDE
- Placa: ESP32S3 Dev Module · Flash 16MB · PSRAM OPI · USB CDC On Boot: Enabled
- Partición: "16M Flash (3MB APP/9.9MB FATFS)"
- Subir por el puerto USB nativo (`usbmodem…`), con el Monitor Serie cerrado
- Librerías: ESP32-audioI2S 4.0.1, GFX Library for Arduino 1.6.9, WiFiManager 2.0.17, PU2CLR RDA5807
- Probado con el core esp32 3.3.12

## Parche obligatorio en ESP32-audioI2S (StreamTheWorld)
La librería se presenta con un User-Agent que dice "Chrome", y con ese User-Agent
StreamTheWorld (Imagina, Concierto, Futuro, Pudahuel, ADN, Activa, Rock & Pop,
FMDOS, Corazón, Los 40) no manda el colchón inicial de audio. El búfer queda en
~1 s y aparece "slow stream". Con un User-Agent tipo VLC manda ~13 s de golpe.

`parche_audioI2S_user_agent.diff` agrega 2 líneas en `src/Audio.cpp`
(en `connecttohost()` y `httpPrint()`) que usan el User-Agent de VLC solo cuando
el host contiene "streamtheworld". **Si actualizas la librería, hay que volver a
aplicarlo**:

```
cd ~/Documents/Arduino/libraries/ESP32-audioI2S-master
patch -p1 < /ruta/a/firmware/parche_audioI2S_user_agent.diff
```

Resultado medido (dic 2026): las radios de StreamTheWorld pasan de 1,1 s a 10–12 s de búfer y 0 "slow stream".

## Otros ajustes del sketch para estas radios
- En StreamTheWorld va primero el MP3 128 kbps (`_SC`) y el AAC (HE-AAC v2, más pesado) queda de respaldo.
- La tarea que llama a `audio->loop()` corre en el core 1; la librería decodifica sola en el core 0.
- Cada 2 s el Monitor Serie muestra `[bufer]` con los segundos de audio guardados.
