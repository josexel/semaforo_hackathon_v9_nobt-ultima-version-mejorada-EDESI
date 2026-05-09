# 🚦 Semáforo IoT — v9 (Sin Bluetooth)

> ESP32 · WiFi AP · WebSocket · Dashboard Web · Sensor IR · Botón SOS

---

## 📋 Descripción

Sistema de semáforo inteligente basado en **ESP32** con panel de control web en tiempo real. La versión 9 elimina completamente el módulo Bluetooth (que generaba conflictos de radio con el WiFi AP) y migra **toda la configuración al Dashboard web**, logrando un arranque WiFi limpio desde el primer segundo.

---

## ✨ Características principales

- **Dashboard web** accesible desde cualquier navegador, sin app adicional
- **WebSocket en tiempo real** — el panel se actualiza solo, sin recargar
- **Sensor IR** de invasión peatonal con alarma sonora, historial y estadísticas por hora
- **Botón SOS** con clasificación de emergencias por número de pulsaciones
- **Pantalla OLED 128×64** con scroll de mensajes e ícono animado del semáforo
- **Buzzer PWM no bloqueante** — beeps configurables por tipo de evento
- **Persistencia NVS (flash)** — la configuración sobrevive reinicios
- **Comunicación UDP** hacia nodo secundario ESP8266
- **FreeRTOS dual-core** — servidor web en Core 0, lógica del semáforo en Core 1
- **Restauración de fábrica** desde el Dashboard

---

## 🔧 Hardware requerido

| Componente | GPIO |
|---|---|
| LED Rojo | 18 |
| LED Verde | 2 |
| LED Amarillo | 5 |
| Buzzer | 15 |
| Sensor IR (obstáculo) | 23 |
| Botón SOS | 4 (INPUT_PULLUP) |
| Pantalla OLED SSD1306 | I²C — dirección `0x3C` |

---

## 📚 Librerías necesarias

Instalar desde el **Library Manager** del Arduino IDE:

| Librería | Versión recomendada |
|---|---|
| `Adafruit GFX Library` | ≥ 1.11 |
| `Adafruit SSD1306` | ≥ 2.5 |
| `ArduinoJson` | ≥ 6.x |
| `WebSockets` (Markus Sattler) | ≥ 2.3 |

`WiFi`, `WebServer`, `Preferences` y `WiFiUdp` vienen incluidas en el ESP32 Arduino Core.

---

## ⚙️ Configuración del Arduino IDE

| Parámetro | Valor |
|---|---|
| Board | ESP32 Dev Module |
| Partition Scheme | **Huge APP (3MB No OTA)** ⚠️ |
| CPU Frequency | 240 MHz |
| Flash Frequency | 80 MHz |
| Upload Speed | 921600 |

> La partición **Huge APP** es **obligatoria** — el HTML del dashboard vive en PROGMEM y no cabe en la partición por defecto.

---

## 🚀 Primeros pasos

**1. Flashear el firmware**
```
Abre semaforo_hackathon_v9_nobt.ino en Arduino IDE
Selecciona la placa y el puerto correcto
Haz clic en Upload
```

**2. Conectarse al semáforo**
```
Red WiFi:   Semaforo_IoT
Contraseña: (ninguna — red abierta)
```

**3. Abrir el Dashboard**
```
http://192.168.4.1
```

---

## 🖥️ Dashboard Web — Pestañas

| Pestaña | Función |
|---|---|
| 📊 **Monitor** | Estado en vivo, estadísticas IR, historial de invasiones y emergencias SOS |
| ⏱ **Tiempos** | Duración de cada fase (Rojo 1–60 s, Verde 1–60 s, Amarillo 1–30 s) |
| 💬 **Mensajes** | Texto del scroll OLED por fase (máx. 60 caracteres) |
| 🔔 **Buzzer** | Cantidad, duración, pausa y frecuencia de los beeps |
| 🚗 **Alarma IR** | Beeps, tono y cooldown de la alarma de invasión peatonal |
| 🕹️ **Control** | Pausar/reanudar ciclo, forzar fases, probar hardware, restaurar fábrica |

---

## 🆘 Botón SOS

Clasifica la emergencia según pulsaciones dentro de una ventana de **600 ms**:

| Pulsaciones | Emergencia |
|---|---|
| 1 | 🚗 Accidente |
| 2 | 🔫 Atraco / Robo |
| 3 | 🏥 Emergencia médica |

Cada activación dispara: scroll OLED · buzzer urgente (6 beeps 3000 Hz) · alerta WebSocket · paquete UDP al ESP8266 · contador en OLED.

---

## 🚗 Alarma IR (Invasión peatonal)

Se activa al detectar un obstáculo **durante la fase ROJA**:

1. Muestra `!!! VEHICULO EN PASO !!!` en el scroll OLED
2. Dispara el buzzer con los parámetros de alarma configurados
3. Registra el evento en el historial
4. Envía alerta por WebSocket y UDP
5. Aplica **cooldown** configurable (por defecto 5 s)

---

## 🔄 Ciclo del semáforo

```
ROJO ──(tRojo)──► VERDE ──(tVerde)──► VERDE_PARPADEANDO ──► AMARILLO ──(tAmarillo)──► ROJO
                                       12 parpadeos × 500ms          ↑ buzzer al cambiar
```

---

## 🌐 API REST

| Método | Endpoint | Descripción |
|---|---|---|
| `GET` | `/` | Dashboard HTML |
| `GET` | `/api/stats` | Estado actual (JSON) |
| `GET` | `/api/config` | Configuración actual (JSON) |
| `POST` | `/api/config` | Actualizar parámetros |
| `POST` | `/api/command` | Enviar comando de control |

### Comandos (`POST /api/command`)

```json
{ "cmd": "pausa" }        // Detiene el ciclo automático
{ "cmd": "resume" }       // Reanuda el ciclo
{ "cmd": "rojo" }         // Fuerza ROJO (requiere pausa)
{ "cmd": "verde" }        // Fuerza VERDE (requiere pausa)
{ "cmd": "amarillo" }     // Fuerza AMARILLO (requiere pausa)
{ "cmd": "buzzer" }       // Prueba el buzzer
{ "cmd": "alarma_test" }  // Prueba la alarma IR
{ "cmd": "sos_1" }        // Simula SOS Accidente
{ "cmd": "sos_2" }        // Simula SOS Atraco
{ "cmd": "sos_3" }        // Simula SOS Emergencia médica
{ "cmd": "defaults" }     // Restaura valores de fábrica
```

---

## 📡 WebSocket

```
ws://192.168.4.1:81
```

Broadcast cada **1 segundo** y en cada evento. Payload de ejemplo:

```json
{
  "estado": "ROJO",
  "totalEventos": 12,
  "eventosHora": 3,
  "sensorIR": false,
  "uptime": 345,
  "nuevaAlarma": false,
  "totalSos": 1,
  "nuevaSos": false,
  "tipoSos": "",
  "conteoHora": [0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,3,2,0,0,0]
}
```

---

## 🔀 Arquitectura del sistema

```
┌─────────────────────────────────┐        UDP :4210
│           ESP32 (v9)            │ ──────────────────► ESP8266
│                                 │
│  Core 0 ── WebServer + WS       │
│  Core 1 ── Semáforo + SOS + IR  │
│                                 │
│  GPIO 18  LED Rojo              │
│  GPIO 2   LED Verde             │
│  GPIO 5   LED Amarillo          │
│  GPIO 15  Buzzer PWM            │
│  GPIO 23  Sensor IR             │
│  GPIO 4   Botón SOS             │
│  I²C      OLED SSD1306          │
└─────────────────────────────────┘
         ↕ WebSocket :81
    Navegador / Dashboard
    http://192.168.4.1
```

---

## 📝 Valores por defecto

| Parámetro | Valor |
|---|---|
| Tiempo rojo | 6 s |
| Tiempo verde | 6 s |
| Tiempo amarillo | 3.5 s |
| Beeps por cambio | 3 · 200 ms ON · 200 ms pausa · 1000 Hz |
| Velocidad scroll OLED | 4 |
| Beeps alarma IR | 5 · 2500 Hz · cooldown 5 s |
| Mensaje rojo | `DETENGASE TE ESPERAN EN CASA` |
| Mensaje verde | `SIGA CON PRECAUCION` |
| Mensaje amarillo | `PRECAUCION ZONA ESCOLAR` |

---

## 📌 Changelog

### v9 — Sin Bluetooth
- ❌ Bluetooth eliminado (conflicto de radio con WiFi AP)
- ✅ WiFi AP arranca limpio desde el primer segundo
- ✅ Toda la configuración en el Dashboard web
- ✅ Serial USB activo para debug (reemplaza monitor BT)

| Versión | Descripción |
|---|---|
| v8 | WebConfig + Bluetooth coexistencia |
| v7 | Botón SOS con clasificación por pulsos |
| v6– | Arquitectura base IR + OLED + NVS |

---

## 👤 Autor

**Jose** — Proyecto Hackathon / WEEF 2026 · Barranquilla, Colombia

---

## 📄 Licencia

MIT License — libre para usar, modificar y distribuir con atribución.
