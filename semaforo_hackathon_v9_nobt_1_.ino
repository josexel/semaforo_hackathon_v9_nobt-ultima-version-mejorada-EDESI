/*
  ================================================================
   SEMAFORO ESP32 - HACKATHON EDITION v9 — SIN BLUETOOTH
   Basado en: semaforo_hackathon_v8_webconfig
  ----------------------------------------------------------------
   CAMBIOS v9:
     - Bluetooth eliminado por completo (causaba conflicto de radio
       con el WiFi AP e impedía conectarse a la red abierta)
     - Toda la configuración se hace desde el Dashboard web
     - WiFi AP arranca limpio desde el primer segundo de encendido
     - Serial USB queda activo para debug desde el IDE
  ----------------------------------------------------------------
   HARDWARE:
     LED_GREEN  GPIO 2  |  LED_YELLOW GPIO 5  |  LED_RED  GPIO 18
     BUZZER     GPIO 15 |  SENSOR_IR   GPIO 23
     BTN_SOS    GPIO 4  (pull-up interna)
  ----------------------------------------------------------------
   ACCESO AL DASHBOARD:
     1. Conectar el celular/PC a la red Wi-Fi: "Semaforo_IoT"
        (red abierta, sin contraseña)
     2. Abrir el navegador en: http://192.168.4.1
  ================================================================
*/

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <WiFiUdp.h>
#include <ArduinoJson.h>

// ================================================================
// PINES
// ================================================================
#define LED_GREEN   2
#define LED_YELLOW  5
#define LED_RED     18
#define BUZZER      15
#define SENSOR_IR   23
#define BTN_SOS     4

// ================================================================
// PANTALLA OLED
// ================================================================
#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT 64
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);

// ================================================================
// WIFI / SERVIDORES
// ================================================================
#define WIFI_SSID  "Semaforo_IoT"   // red abierta, sin contraseña
#define ESP8266_IP "192.168.4.2"
#define UDP_PORT   4210

WebServer        webServer(80);
WebSocketsServer webSocket(81);
WiFiUDP          udp;
Preferences      prefs;

// ================================================================
// CONFIGURACION (persistida en flash NVS)
// ================================================================
struct Config {
  unsigned long tRojo;
  unsigned long tVerde;
  unsigned long tAmarillo;
  char          msgRojo[61];
  char          msgVerde[61];
  char          msgAmarillo[61];
  int           beeps;
  int           beepDuracion;
  int           beepPausa;
  int           beepFrecuencia;
  int           scrollVelocidad;
  int           alarmaBeeps;
  int           alarmaFrecuencia;
  unsigned long alarmaCooldown;
};

Config cfg = {
  6000, 6000, 3500,
  "DETENGASE TE ESPERAN EN CASA",
  "SIGA CON PRECAUCION",
  "PRECAUCION ZONA ESCOLAR",
  3, 200, 200, 1000,
  4,
  5, 2500, 5000
};

// ================================================================
// ESTADISTICAS IR
// ================================================================
#define MAX_EVENTOS 50
struct Evento { unsigned long timestamp; };
Evento        historial[MAX_EVENTOS];
int           totalEventos    = 0;
int           indiceHistorial = 0;
int           inversionesHora = 0;
unsigned long tUltimaInvasion = 0;
int           conteoHora[24]  = {0};

void registrarEvento() {
  unsigned long ahora = millis();
  historial[indiceHistorial].timestamp = ahora;
  indiceHistorial = (indiceHistorial + 1) % MAX_EVENTOS;
  totalEventos++;
  tUltimaInvasion = ahora;
  int hora = (int)((ahora / 60000UL) % 24);
  conteoHora[hora]++;
  inversionesHora = 0;
  for (int i = 0; i < MAX_EVENTOS; i++) {
    if (historial[i].timestamp > 0 &&
        (ahora - historial[i].timestamp) < 3600000UL)
      inversionesHora++;
  }
}

// ================================================================
// ESTADO DEL SEMAFORO
// ================================================================
enum Estado { ROJO, VERDE, VERDE_PARPADEANDO, AMARILLO };
Estado        estadoActual   = ROJO;
bool          pausado        = false;
unsigned long tInicio        = 0;
int           parpadeoCount  = 0;
bool          parpadeoEstado = false;
unsigned long tParpadeo      = 0;

// ================================================================
// ALARMA PEATONAL (IR)
// ================================================================
enum AlarmEstado { ALARMA_INACTIVA, ALARMA_SONANDO, ALARMA_ENFRIANDO };
AlarmEstado   alarmaEstado    = ALARMA_INACTIVA;
int           alarmaBeepNum   = 0;
bool          alarmaBeepOn    = false;
unsigned long tAlarma         = 0;
unsigned long tCooldownInicio = 0;
char          msgAnterior[61] = "";

#define ALARMA_BEEP_ON_MS  150
#define ALARMA_BEEP_OFF_MS 100
const char*   MSG_ALARMA = "!!! VEHICULO EN PASO !!!";

// ================================================================
// BUZZER NO BLOQUEANTE (cambio de fase)
// ================================================================
bool          buzzerActivo     = false;
int           buzzerBeepActual = 0;
bool          buzzerBeepOn     = false;
unsigned long tBuzzer          = 0;

void sonarBuzzerNB() {
  ledcAttach(BUZZER, cfg.beepFrecuencia, 8);
  buzzerActivo     = true;
  buzzerBeepActual = 0;
  buzzerBeepOn     = false;
  tBuzzer          = millis();
}

void tickBuzzer() {
  if (!buzzerActivo) return;
  unsigned long ahora = millis();
  if (buzzerBeepActual >= cfg.beeps) {
    ledcWriteTone(BUZZER, 0);
    ledcDetach(BUZZER);
    buzzerActivo = false;
    return;
  }
  if (!buzzerBeepOn) {
    if (ahora - tBuzzer >= (unsigned long)cfg.beepPausa) {
      ledcWriteTone(BUZZER, cfg.beepFrecuencia);
      buzzerBeepOn = true;
      tBuzzer = ahora;
    }
  } else {
    if (ahora - tBuzzer >= (unsigned long)cfg.beepDuracion) {
      ledcWriteTone(BUZZER, 0);
      buzzerBeepOn = false;
      buzzerBeepActual++;
      tBuzzer = ahora;
    }
  }
}

// ================================================================
// BOTON SOS (GPIO 4, INPUT_PULLUP)
// ================================================================
#define SOS_DEBOUNCE_MS   50
#define SOS_VENTANA_MS   600
#define SOS_COOLDOWN_MS 10000

int           sosPulsaciones    = 0;
bool          sosEsperandoMas   = false;
bool          sosCooldownActivo = false;
unsigned long tSosUltimoPulso   = 0;
unsigned long tSosVentana       = 0;
unsigned long tSosCooldown      = 0;
bool          sosBtnAnterior    = HIGH;
int           totalEmergencias  = 0;

// -- Buzzer SOS urgente --
bool          sosBuzzerActivo = false;
int           sosBuzzerStep   = 0;
unsigned long tSosBuzzer      = 0;
#define SOS_BEEP_FREQ 3000
#define SOS_BEEP_ON    100
#define SOS_BEEP_OFF    80
#define SOS_BEEP_NUM     6

const char* tipoEmergencia(int pulsos) {
  switch (pulsos) {
    case 1:  return "ACCIDENTE";
    case 2:  return "ATRACO";
    case 3:  return "EMERGENCIA MEDICA";
    default: return "EMERGENCIA";
  }
}

// ================================================================
// SCROLL OLED
// ================================================================
#define SCROLL_CHAR_W 12
#define SCROLL_Y      24
#define ICONO_R        5

String        scrollTexto = "";
int           scrollX     = SCREEN_WIDTH;
int           scrollAncho = 0;
unsigned long tScroll     = 0;
int           scrollPaso  = 2;

int calcularPaso(int vel)      { return map(vel, 1, 10, 1, 6);   }
int calcularIntervalo(int vel) { return map(vel, 1, 10, 40, 10); }

// ================================================================
// PROTOTIPOS ADELANTADOS
// ================================================================
void iniciarScroll(const char* texto);
void enviarEstadoWS(bool nuevaAlarma = false, bool nuevaSos = false, const char* tipoSos = "");
void activarEmergencia(int pulsos);
void activarRojo();
void activarVerde();
void activarAmarillo();
void activarAlarma();
void apagarTodos();
void tickAlarma();
void tickScroll();
void dibujarIcono(Estado e);
void dibujarTextoScroll(int x, int y);
void cargarConfig();
void guardarConfig();
void restaurarDefaults();
String buildJsonEstado(bool nuevaAlarma, bool nuevaSos, const char* tipoSos);
String buildJsonConfig();
void manejarGetConfig();
void manejarPostConfig();
void manejarPostCommand();
void servirDashboard();
void iniciarWiFi();
void iniciarWebServer();
void webSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length);
void enviarAlertaUDP();
void iniciarSosBuzzer();
void tickSosBuzzer();
void tickBotonSos();
void logSerial(String msg);

// ================================================================
// UTILIDAD: log por Serial USB (reemplaza el BT)
// ================================================================
void logSerial(String msg) {
  Serial.println(msg);
}

// ================================================================
// HTML DEL DASHBOARD (PROGMEM)
// ================================================================
const char DASHBOARD_HTML[] PROGMEM = R"rawhtml(
<!DOCTYPE html>
<html lang="es">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Semaforo IoT v9</title>
<style>
  @import url('https://fonts.googleapis.com/css2?family=Share+Tech+Mono&family=Exo+2:wght@400;600;700;900&display=swap');
  :root {
    --bg:      #07090f;
    --surface: #0b0e16;
    --card:    #0f1520;
    --border:  #1a2338;
    --accent:  #00e5ff;
    --red:     #ff3d3d;
    --green:   #00e676;
    --yellow:  #ffd600;
    --orange:  #ff6d00;
    --muted:   #3d5068;
    --text:    #b0bec5;
    --mono:    'Share Tech Mono', monospace;
    --sans:    'Exo 2', sans-serif;
  }
  *, *::before, *::after { box-sizing: border-box; margin: 0; padding: 0; }
  html { scroll-behavior: smooth; }
  body { font-family: var(--sans); background: var(--bg); color: var(--text);
         min-height: 100vh; }

  /* HEADER */
  header {
    background: linear-gradient(90deg,#060810,#0b0e16);
    padding: 13px 22px; border-bottom: 1px solid var(--border);
    display: flex; align-items: center; gap: 14px;
    position: sticky; top: 0; z-index: 200;
    box-shadow: 0 1px 30px rgba(0,229,255,0.06);
  }
  header h1 { font-size: 1.15rem; font-weight: 900; color: #fff;
              letter-spacing: 1px; flex: 1; }
  header h1 span { color: var(--accent); }
  .badge { padding: 4px 12px; border-radius: 20px; font-size: 0.7rem;
           font-weight: 700; font-family: var(--mono); letter-spacing: 1px; }
  .badge-ok  { background:rgba(0,230,118,.1);  color:var(--green);  border:1px solid rgba(0,230,118,.2); }
  .badge-err { background:rgba(255,61,61,.1);  color:var(--red);    border:1px solid rgba(255,61,61,.2); }
  .ws-dot { width:7px;height:7px;border-radius:50%;background:#333;
            display:inline-block;margin-right:6px;transition:all .3s; }
  .ws-dot.on { background:var(--green); box-shadow:0 0 6px var(--green); }

  /* TABS */
  nav.tabs { display:flex; gap:0; background:var(--surface);
             border-bottom:1px solid var(--border); padding:0 20px; }
  .tab { padding:12px 22px; cursor:pointer; font-size:0.8rem; font-weight:700;
         color:var(--muted); border-bottom:2px solid transparent;
         transition:all .2s; letter-spacing:.5px; text-transform:uppercase;
         white-space:nowrap; }
  .tab:hover { color:var(--text); }
  .tab.active { color:var(--accent); border-bottom-color:var(--accent); }

  .panel { display:none; }
  .panel.active { display:block; }

  /* GRID */
  .grid { display:grid; grid-template-columns:repeat(auto-fit,minmax(270px,1fr));
          gap:15px; padding:18px; }
  .card { background:var(--card); border-radius:11px; padding:18px;
          border:1px solid var(--border); }
  .card h2 { font-size:.68rem; text-transform:uppercase; letter-spacing:2px;
             color:var(--muted); margin-bottom:14px; font-family:var(--mono); }

  /* SEMAFORO */
  .semaforo-caja { background:#040508; border-radius:18px; padding:13px 9px;
    width:66px; margin:0 auto 12px; border:2px solid #111a28;
    box-shadow:inset 0 2px 8px rgba(0,0,0,.6), 0 0 24px rgba(0,0,0,.3);
    display:flex; flex-direction:column; gap:9px; align-items:center; }
  .luz { width:36px;height:36px;border-radius:50%;border:2px solid #080d14;
         background:#0d1520; transition:all .4s; }
  .luz.on-rojo    { background:var(--red);    box-shadow:0 0 18px var(--red),   0 0 36px rgba(255,61,61,.25); }
  .luz.on-amarillo{ background:var(--yellow); box-shadow:0 0 18px var(--yellow),0 0 36px rgba(255,214,0,.25); }
  .luz.on-verde   { background:var(--green);  box-shadow:0 0 18px var(--green), 0 0 36px rgba(0,230,118,.25); }

  /* STATS */
  .stat-row { display:flex; justify-content:space-between; align-items:center;
              padding:9px 0; border-bottom:1px solid var(--border); }
  .stat-row:last-child { border-bottom:none; }
  .stat-val { font-size:1.5rem; font-weight:900; color:#fff; font-family:var(--mono); }
  .stat-lbl { font-size:.75rem; color:var(--muted); }

  /* CHART */
  .chart { display:flex; align-items:flex-end; gap:2px; height:72px; margin-top:8px; }
  .bar-wrap { flex:1; display:flex; flex-direction:column; align-items:center; gap:2px; }
  .bar { width:100%; background:linear-gradient(180deg,#ff3d3d,#6b1111);
         border-radius:2px 2px 0 0; min-height:2px; transition:height .5s; }
  .bar-lbl { font-size:.48rem; color:#253040; font-family:var(--mono); }

  /* HISTORIAL */
  .evento { display:flex; justify-content:space-between; padding:7px 10px;
            background:#080d16; border-radius:5px; margin-bottom:4px;
            border-left:3px solid var(--red); font-size:.78rem; font-family:var(--mono); }
  .sos-item { display:flex; justify-content:space-between; align-items:center;
              padding:8px 10px; background:#0d0904; border-radius:5px; margin-bottom:4px;
              border-left:4px solid var(--orange); font-size:.78rem; font-family:var(--mono); }
  .sos-tipo { font-weight:700; color:#ff9800; }

  /* ESTADO BADGE */
  .estado-badge { display:inline-block; padding:5px 14px; border-radius:20px;
                  font-weight:900; font-size:.85rem; margin-top:8px;
                  font-family:var(--mono); letter-spacing:1px; }
  .estado-ROJO    { background:rgba(255,61,61,.12);  color:var(--red);    border:1px solid rgba(255,61,61,.25); }
  .estado-VERDE   { background:rgba(0,230,118,.12);  color:var(--green);  border:1px solid rgba(0,230,118,.25); }
  .estado-AMARILLO{ background:rgba(255,214,0,.12);  color:var(--yellow); border:1px solid rgba(255,214,0,.25); }
  .uptime-lbl { text-align:center; margin-top:10px; font-size:.75rem;
                color:var(--muted); font-family:var(--mono); }

  /* ALERTAS FLASH */
  #alerta     { display:none; position:fixed; inset:0; background:rgba(255,61,61,.08);
                border:3px solid var(--red); z-index:998; pointer-events:none;
                animation:flash .5s ease; }
  #alerta-sos { display:none; position:fixed; inset:0; background:rgba(255,109,0,.12);
                border:5px solid var(--orange); z-index:999; pointer-events:none;
                animation:flashSos .8s ease; }
  @keyframes flash    { 0%{opacity:1}100%{opacity:0} }
  @keyframes flashSos { 0%{opacity:1}50%{opacity:.6}100%{opacity:0} }

  /* ---- PANEL CONFIGURACION ---- */
  .cfg-section { padding:18px; }
  .cfg-section > p.hint {
    color:var(--muted); font-size:.75rem; font-family:var(--mono);
    margin-bottom:18px; line-height:1.6;
    background:rgba(0,229,255,.04); border:1px solid rgba(0,229,255,.1);
    border-radius:7px; padding:10px 14px;
  }
  .cfg-header { display:flex; justify-content:space-between; align-items:center;
                flex-wrap:wrap; gap:10px; margin-bottom:18px; }
  .cfg-header h2 { font-size:.95rem; font-weight:900; color:#fff; }

  .cfg-grid { display:grid; grid-template-columns:repeat(auto-fit,minmax(280px,1fr));
              gap:14px; }
  .cfg-group { background:var(--card); border-radius:10px; padding:16px;
               border:1px solid var(--border); }
  .cfg-group h3 { font-size:.68rem; text-transform:uppercase; letter-spacing:2px;
                  color:var(--accent); margin-bottom:14px; font-family:var(--mono); }

  .field { margin-bottom:11px; }
  .field label { display:block; font-size:.75rem; color:var(--muted);
                 margin-bottom:4px; font-family:var(--mono); }
  .field input[type=number],
  .field input[type=text],
  .field textarea {
    width:100%; background:#060a10; border:1px solid var(--border);
    border-radius:6px; padding:8px 11px; color:var(--text);
    font-family:var(--mono); font-size:.85rem; outline:none; transition:border-color .2s;
  }
  .field input[type=number]:focus,
  .field input[type=text]:focus,
  .field textarea:focus { border-color:var(--accent); }
  .field textarea { resize:vertical; min-height:50px; }
  .field .hint { font-size:.65rem; color:#1e2d3d; margin-top:3px; font-family:var(--mono); }
  .field input[type=range] { width:100%; accent-color:var(--accent); cursor:pointer; }
  .field .range-row { display:flex; justify-content:space-between; align-items:center; }
  .field .range-val { font-family:var(--mono); color:var(--accent); font-size:.9rem;
                      font-weight:700; min-width:28px; text-align:right; }

  .save-row { display:flex; gap:9px; margin-top:14px; flex-wrap:wrap; align-items:center; }
  .save-status { font-family:var(--mono); font-size:.72rem; color:var(--muted);
                 transition:color .3s; }

  /* BOTONES */
  .btn { padding:8px 18px; border-radius:7px; border:none; cursor:pointer;
         font-family:var(--sans); font-weight:700; font-size:.82rem;
         letter-spacing:.4px; transition:all .2s; }
  .btn-primary { background:var(--accent); color:#000; }
  .btn-primary:hover { background:#33eeff; box-shadow:0 0 14px rgba(0,229,255,.3); }
  .btn-danger  { background:rgba(255,61,61,.12);  color:var(--red);    border:1px solid rgba(255,61,61,.25); }
  .btn-danger:hover  { background:rgba(255,61,61,.22); }
  .btn-warn    { background:rgba(255,109,0,.12);  color:var(--orange); border:1px solid rgba(255,109,0,.25); }
  .btn-warn:hover    { background:rgba(255,109,0,.22); }
  .btn-success { background:rgba(0,230,118,.12);  color:var(--green);  border:1px solid rgba(0,230,118,.25); }
  .btn-success:hover { background:rgba(0,230,118,.22); }
  .btn-ghost   { background:rgba(255,255,255,.05);color:var(--text);   border:1px solid var(--border); }
  .btn-ghost:hover { background:rgba(255,255,255,.09); }
  .btn-sm { padding:6px 13px; font-size:.76rem; }

  /* PANEL CONTROL */
  .ctrl-section { padding:18px; }
  .ctrl-block { background:var(--card); border-radius:10px; padding:16px;
                border:1px solid var(--border); margin-bottom:14px; }
  .ctrl-block h3 { font-size:.68rem; text-transform:uppercase; letter-spacing:2px;
                   color:var(--muted); font-family:var(--mono); margin-bottom:12px; }
  .ctrl-row { display:flex; flex-wrap:wrap; gap:9px; }
  .ctrl-sep  { border:none; border-top:1px solid var(--border); margin:0; }

  /* LOG */
  .log-box { font-family:var(--mono); font-size:.75rem; color:var(--text);
             max-height:190px; overflow-y:auto; line-height:1.75; }
  .log-ok  { color:var(--green); }
  .log-err { color:var(--red); }
  .log-warn{ color:var(--yellow); }

  /* TOAST */
  #toast { position:fixed; bottom:22px; right:22px; z-index:9999;
           background:var(--card); border:1px solid var(--border);
           border-radius:10px; padding:13px 18px; font-family:var(--mono);
           font-size:.82rem; opacity:0; transform:translateY(10px);
           transition:all .3s; pointer-events:none; max-width:300px; }
  #toast.show { opacity:1; transform:translateY(0); }
  #toast.ok  { border-color:var(--green); color:var(--green); }
  #toast.err { border-color:var(--red);   color:var(--red);   }
  #toast.warn{ border-color:var(--yellow);color:var(--yellow);}

  /* MISC */
  .sos-count { font-size:2rem; font-weight:900; color:var(--orange); font-family:var(--mono); }
  footer { text-align:center; padding:14px; color:#182030; font-size:.68rem; font-family:var(--mono); }
  .divider { border:none; border-top:1px solid var(--border); margin:14px 0; }

  @media(max-width:500px){
    nav.tabs { overflow-x:auto; }
    .tab { padding:11px 14px; font-size:.72rem; }
  }
</style>
</head>
<body>
<div id="alerta"></div>
<div id="alerta-sos"></div>
<div id="toast"></div>

<header>
  <span style="font-size:1.4rem">🚦</span>
  <h1>SEMAFORO <span>IoT</span> &mdash; v9</h1>
  <span class="badge badge-ok" id="ws-status">
    <span class="ws-dot" id="ws-dot"></span>CONECTANDO
  </span>
</header>

<nav class="tabs">
  <div class="tab active" onclick="showTab('monitor')">📊 Monitor</div>
  <div class="tab" onclick="showTab('tiempos')">⏱ Tiempos</div>
  <div class="tab" onclick="showTab('mensajes')">💬 Mensajes</div>
  <div class="tab" onclick="showTab('buzzer')">🔔 Buzzer</div>
  <div class="tab" onclick="showTab('alarma')">🚗 Alarma IR</div>
  <div class="tab" onclick="showTab('control')">🕹️ Control</div>
</nav>

<!-- ===== TAB MONITOR ===== -->
<div class="panel active" id="tab-monitor">
  <div class="grid">

    <div class="card">
      <h2>Estado actual</h2>
      <div class="semaforo-caja">
        <div class="luz" id="luz-rojo"></div>
        <div class="luz" id="luz-amarillo"></div>
        <div class="luz" id="luz-verde"></div>
      </div>
      <div style="text-align:center">
        <span class="estado-badge" id="estado-lbl">---</span>
      </div>
      <div class="uptime-lbl" id="uptime-lbl">Uptime: --</div>
    </div>

    <div class="card">
      <h2>Invasiones sensor IR</h2>
      <div class="stat-row">
        <span class="stat-lbl">Total registradas</span>
        <span class="stat-val" id="total-eventos">0</span>
      </div>
      <div class="stat-row">
        <span class="stat-lbl">Última hora</span>
        <span class="stat-val" id="eventos-hora">0</span>
      </div>
      <div class="stat-row">
        <span class="stat-lbl">Última detección</span>
        <span class="stat-val" style="font-size:1rem" id="ultima-det">---</span>
      </div>
      <div class="stat-row">
        <span class="stat-lbl">Sensor IR ahora</span>
        <span class="stat-val" style="font-size:1rem" id="sensor-ir">---</span>
      </div>
    </div>

    <div class="card" style="border-color:rgba(255,109,0,.25)">
      <h2 style="color:var(--orange)">🆘 Emergencias SOS</h2>
      <div class="stat-row">
        <span class="stat-lbl">Total</span>
        <span class="sos-count" id="total-sos">0</span>
      </div>
      <div class="stat-row">
        <span class="stat-lbl">Última</span>
        <span class="stat-val" style="font-size:1rem;color:var(--orange)" id="ultima-sos">Sin eventos</span>
      </div>
      <div style="margin-top:10px;font-size:.7rem;color:var(--muted);line-height:1.9;font-family:var(--mono)">
        1 pulso &rarr; 🚗 Accidente<br>
        2 pulsos &rarr; 🔫 Atraco / Robo<br>
        3 pulsos &rarr; 🏥 Emergencia médica
      </div>
    </div>

    <div class="card">
      <h2>Invasiones por hora</h2>
      <div class="chart" id="chart"></div>
    </div>

    <div class="card">
      <h2>Historial IR</h2>
      <div id="historial-list"><p style="color:var(--muted);font-size:.8rem">Sin eventos aún...</p></div>
    </div>

    <div class="card" style="border-color:rgba(255,109,0,.15)">
      <h2 style="color:var(--orange)">Historial SOS</h2>
      <div id="sos-list"><p style="color:var(--muted);font-size:.8rem">Sin emergencias aún...</p></div>
    </div>

  </div>
</div>

<!-- ===== TAB TIEMPOS ===== -->
<div class="panel" id="tab-tiempos">
  <div class="cfg-section">
    <p class="hint">⏱ Configura cuántos segundos dura cada fase del semáforo. Los cambios se aplican en el siguiente ciclo y se guardan permanentemente en flash.</p>
    <div class="cfg-grid">
      <div class="cfg-group">
        <h3>🔴 Fase Roja</h3>
        <div class="field">
          <label>Duración (segundos)</label>
          <input type="number" id="cfg-tRojo" min="1" max="60" value="6">
          <div class="hint">Rango permitido: 1 – 60 segundos</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('tRojo', 'cfg-tRojo', 1, 60, 'st-tRojo')">Guardar</button>
          <span class="save-status" id="st-tRojo"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>🟢 Fase Verde</h3>
        <div class="field">
          <label>Duración (segundos)</label>
          <input type="number" id="cfg-tVerde" min="1" max="60" value="6">
          <div class="hint">Rango permitido: 1 – 60 segundos</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('tVerde', 'cfg-tVerde', 1, 60, 'st-tVerde')">Guardar</button>
          <span class="save-status" id="st-tVerde"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>🟡 Fase Amarilla</h3>
        <div class="field">
          <label>Duración (segundos)</label>
          <input type="number" id="cfg-tAmarillo" min="1" max="30" value="3">
          <div class="hint">Rango permitido: 1 – 30 segundos</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('tAmarillo', 'cfg-tAmarillo', 1, 30, 'st-tAmarillo')">Guardar</button>
          <span class="save-status" id="st-tAmarillo"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>⚡ Guardar todo de una vez</h3>
        <p style="color:var(--muted);font-size:.75rem;font-family:var(--mono);margin-bottom:14px;line-height:1.7">
          Aplica los tres tiempos en una sola operación.
        </p>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarTiempos()">Guardar todos los tiempos</button>
          <span class="save-status" id="st-tiempos-all"></span>
        </div>
      </div>
    </div>
  </div>
</div>

<!-- ===== TAB MENSAJES ===== -->
<div class="panel" id="tab-mensajes">
  <div class="cfg-section">
    <p class="hint">💬 Texto que aparece en el scroll de la pantalla OLED según la fase activa. Máximo 60 caracteres. Se convierte automáticamente a mayúsculas.</p>
    <div class="cfg-grid">
      <div class="cfg-group">
        <h3>🔴 Mensaje en Rojo</h3>
        <div class="field">
          <label>Texto (máx. 60 caracteres)</label>
          <textarea id="cfg-msgRojo" maxlength="60">DETENGASE TE ESPERAN EN CASA</textarea>
          <div class="hint">Actual: <span id="len-msgRojo">0</span>/60 caracteres</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarMensaje('msgRojo','cfg-msgRojo','st-msgRojo')">Guardar</button>
          <span class="save-status" id="st-msgRojo"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>🟢 Mensaje en Verde</h3>
        <div class="field">
          <label>Texto (máx. 60 caracteres)</label>
          <textarea id="cfg-msgVerde" maxlength="60">SIGA CON PRECAUCION</textarea>
          <div class="hint">Actual: <span id="len-msgVerde">0</span>/60 caracteres</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarMensaje('msgVerde','cfg-msgVerde','st-msgVerde')">Guardar</button>
          <span class="save-status" id="st-msgVerde"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>🟡 Mensaje en Amarillo</h3>
        <div class="field">
          <label>Texto (máx. 60 caracteres)</label>
          <textarea id="cfg-msgAmarillo" maxlength="60">PRECAUCION ZONA ESCOLAR</textarea>
          <div class="hint">Actual: <span id="len-msgAmarillo">0</span>/60 caracteres</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarMensaje('msgAmarillo','cfg-msgAmarillo','st-msgAmarillo')">Guardar</button>
          <span class="save-status" id="st-msgAmarillo"></span>
        </div>
      </div>
    </div>
  </div>
</div>

<!-- ===== TAB BUZZER ===== -->
<div class="panel" id="tab-buzzer">
  <div class="cfg-section">
    <p class="hint">🔔 Controla el buzzer que suena al cambiar la fase Amarillo → Rojo. Usa el botón "Probar" para escuchar el sonido con los valores actuales antes de guardar.</p>
    <div class="cfg-grid">
      <div class="cfg-group">
        <h3>Cantidad de beeps</h3>
        <div class="field">
          <div class="range-row">
            <label>Beeps por ciclo</label>
            <span class="range-val" id="val-beeps">3</span>
          </div>
          <input type="range" id="cfg-beeps" min="1" max="10" value="3"
                 oninput="document.getElementById('val-beeps').textContent=this.value">
          <div class="hint">Rango: 1 – 10 beeps</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('beeps','cfg-beeps',1,10,'st-beeps')">Guardar</button>
          <span class="save-status" id="st-beeps"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>Duración del beep (ON)</h3>
        <div class="field">
          <label>Milisegundos encendido</label>
          <input type="number" id="cfg-beepDuracion" min="50" max="1000" step="10" value="200">
          <div class="hint">Rango: 50 – 1000 ms</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('beepDuracion','cfg-beepDuracion',50,1000,'st-beepDur')">Guardar</button>
          <span class="save-status" id="st-beepDur"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>Pausa entre beeps</h3>
        <div class="field">
          <label>Milisegundos apagado</label>
          <input type="number" id="cfg-beepPausa" min="50" max="1000" step="10" value="200">
          <div class="hint">Rango: 50 – 1000 ms</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('beepPausa','cfg-beepPausa',50,1000,'st-beepPausa')">Guardar</button>
          <span class="save-status" id="st-beepPausa"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>Frecuencia del tono</h3>
        <div class="field">
          <div class="range-row">
            <label>Frecuencia (Hz)</label>
            <span class="range-val" id="val-beepFreq">1000</span>
          </div>
          <input type="range" id="cfg-beepFrecuencia" min="200" max="4000" step="50" value="1000"
                 oninput="document.getElementById('val-beepFreq').textContent=this.value">
          <div class="hint">Rango: 200 – 4000 Hz</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('beepFrecuencia','cfg-beepFrecuencia',200,4000,'st-beepFreq')">Guardar</button>
          <button class="btn btn-ghost btn-sm" onclick="enviarCmd('buzzer')">▶ Probar</button>
          <span class="save-status" id="st-beepFreq"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>Velocidad scroll OLED</h3>
        <div class="field">
          <div class="range-row">
            <label>Velocidad (1=lento, 10=rápido)</label>
            <span class="range-val" id="val-scroll">4</span>
          </div>
          <input type="range" id="cfg-scrollVelocidad" min="1" max="10" value="4"
                 oninput="document.getElementById('val-scroll').textContent=this.value">
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('scrollVelocidad','cfg-scrollVelocidad',1,10,'st-scroll')">Guardar</button>
          <span class="save-status" id="st-scroll"></span>
        </div>
      </div>
    </div>
  </div>
</div>

<!-- ===== TAB ALARMA IR ===== -->
<div class="panel" id="tab-alarma">
  <div class="cfg-section">
    <p class="hint">🚗 Parámetros de la alarma que se activa cuando el sensor IR detecta un vehículo invadiendo el paso peatonal durante la fase ROJA.</p>
    <div class="cfg-grid">
      <div class="cfg-group">
        <h3>Beeps de alarma</h3>
        <div class="field">
          <div class="range-row">
            <label>Cantidad de beeps</label>
            <span class="range-val" id="val-alBeeps">5</span>
          </div>
          <input type="range" id="cfg-alarmaBeeps" min="1" max="20" value="5"
                 oninput="document.getElementById('val-alBeeps').textContent=this.value">
          <div class="hint">Rango: 1 – 20 beeps</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('alarmaBeeps','cfg-alarmaBeeps',1,20,'st-alBeeps')">Guardar</button>
          <span class="save-status" id="st-alBeeps"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>Tono de alarma</h3>
        <div class="field">
          <div class="range-row">
            <label>Frecuencia (Hz)</label>
            <span class="range-val" id="val-alFreq">2500</span>
          </div>
          <input type="range" id="cfg-alarmaFrecuencia" min="200" max="4000" step="50" value="2500"
                 oninput="document.getElementById('val-alFreq').textContent=this.value">
          <div class="hint">Rango: 200 – 4000 Hz</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('alarmaFrecuencia','cfg-alarmaFrecuencia',200,4000,'st-alFreq')">Guardar</button>
          <button class="btn btn-ghost btn-sm" onclick="enviarCmd('alarma_test')">▶ Probar</button>
          <span class="save-status" id="st-alFreq"></span>
        </div>
      </div>

      <div class="cfg-group">
        <h3>Cooldown entre alarmas</h3>
        <div class="field">
          <label>Segundos de espera antes de re-activar</label>
          <input type="number" id="cfg-alarmaCooldown" min="1" max="30" value="5">
          <div class="hint">Rango: 1 – 30 segundos</div>
        </div>
        <div class="save-row">
          <button class="btn btn-primary" onclick="guardarCampo('alarmaCooldown','cfg-alarmaCooldown',1,30,'st-alCooldown')">Guardar</button>
          <span class="save-status" id="st-alCooldown"></span>
        </div>
      </div>
    </div>
  </div>
</div>

<!-- ===== TAB CONTROL ===== -->
<div class="panel" id="tab-control">
  <div class="ctrl-section">

    <div class="ctrl-block">
      <h3>Ciclo automático</h3>
      <p style="color:var(--muted);font-size:.75rem;font-family:var(--mono);margin-bottom:12px">
        Pausa el ciclo antes de forzar una fase manualmente.
      </p>
      <div class="ctrl-row">
        <button class="btn btn-warn"    onclick="enviarCmd('pausa')">⏸ Pausar ciclo</button>
        <button class="btn btn-success" onclick="enviarCmd('resume')">▶ Reanudar ciclo</button>
      </div>
    </div>

    <div class="ctrl-block">
      <h3>Fase manual (requiere pausa)</h3>
      <div class="ctrl-row">
        <button class="btn" style="background:rgba(255,61,61,.15);color:var(--red);border:1px solid rgba(255,61,61,.3)"
                onclick="enviarCmd('rojo')">🔴 Forzar ROJO</button>
        <button class="btn" style="background:rgba(0,230,118,.15);color:var(--green);border:1px solid rgba(0,230,118,.3)"
                onclick="enviarCmd('verde')">🟢 Forzar VERDE</button>
        <button class="btn" style="background:rgba(255,214,0,.15);color:var(--yellow);border:1px solid rgba(255,214,0,.3)"
                onclick="enviarCmd('amarillo')">🟡 Forzar AMARILLO</button>
      </div>
    </div>

    <div class="ctrl-block">
      <h3>Pruebas de hardware</h3>
      <div class="ctrl-row">
        <button class="btn btn-ghost"   onclick="enviarCmd('buzzer')">🔔 Probar buzzer</button>
        <button class="btn btn-warn"    onclick="enviarCmd('alarma_test')">🚗 Probar alarma IR</button>
      </div>
    </div>

    <div class="ctrl-block">
      <h3>Simulación SOS (prueba)</h3>
      <div class="ctrl-row">
        <button class="btn btn-warn" onclick="enviarCmd('sos_1')">🚗 SOS Accidente</button>
        <button class="btn btn-warn" onclick="enviarCmd('sos_2')">🔫 SOS Atraco</button>
        <button class="btn btn-warn" onclick="enviarCmd('sos_3')">🏥 SOS Médica</button>
      </div>
    </div>

    <div class="ctrl-block" style="border-color:rgba(255,61,61,.2)">
      <h3>Restaurar fábrica</h3>
      <p style="color:var(--muted);font-size:.75rem;font-family:var(--mono);margin-bottom:12px">
        Restablece todos los parámetros a los valores por defecto y los guarda en flash.
      </p>
      <div class="ctrl-row">
        <button class="btn btn-danger" onclick="restaurarDefaults()">⚠ Restaurar valores por defecto</button>
      </div>
    </div>

    <div class="ctrl-block">
      <div style="display:flex;justify-content:space-between;align-items:center;margin-bottom:10px">
        <h3 style="margin:0">Log de respuestas</h3>
        <button class="btn btn-ghost btn-sm" onclick="document.getElementById('cmd-log').innerHTML=''">Limpiar</button>
      </div>
      <div class="log-box" id="cmd-log">
        <span style="color:var(--muted)">-- esperando comandos --</span>
      </div>
    </div>

  </div>
</div>

<footer>ESP32 Semáforo IoT v9 &bull; Sin Bluetooth &bull; WiFi AP: Semaforo_IoT &bull; ws://192.168.4.1:81</footer>

<script>
// ================================================================
// WebSocket
// ================================================================
let ws;
let eventos    = [];
let eventosSos = [];
let conteoHora = new Array(24).fill(0);

function conectar() {
  ws = new WebSocket('ws://' + location.hostname + ':81');
  ws.onopen  = () => actualizarWsStatus(true);
  ws.onclose = () => { actualizarWsStatus(false); setTimeout(conectar, 2000); };
  ws.onmessage = ev => { try { actualizar(JSON.parse(ev.data)); } catch(e){} };
}

function actualizarWsStatus(ok) {
  const dot = document.getElementById('ws-dot');
  const lbl = document.getElementById('ws-status');
  if (ok) {
    dot.className = 'ws-dot on';
    lbl.innerHTML = '<span class="ws-dot on"></span>EN VIVO';
    lbl.className = 'badge badge-ok';
  } else {
    dot.className = 'ws-dot';
    lbl.innerHTML = '<span class="ws-dot"></span>DESCONECTADO';
    lbl.className = 'badge badge-err';
  }
}

// ================================================================
// Actualizar Monitor
// ================================================================
function actualizar(d) {
  ['rojo','amarillo','verde'].forEach(c =>
    document.getElementById('luz-'+c).className = 'luz');
  const estado = d.estado || '';
  if (estado === 'ROJO')     document.getElementById('luz-rojo').className     = 'luz on-rojo';
  if (estado === 'VERDE' || estado === 'VERDE_PARPADEANDO')
                             document.getElementById('luz-verde').className    = 'luz on-verde';
  if (estado === 'AMARILLO' || estado === 'VERDE_PARPADEANDO')
                             document.getElementById('luz-amarillo').className = 'luz on-amarillo';

  const lbl = document.getElementById('estado-lbl');
  lbl.textContent = estado.replace(/_/g,' ');
  lbl.className   = 'estado-badge estado-' + estado.split('_')[0];

  document.getElementById('total-eventos').textContent = d.totalEventos || 0;
  document.getElementById('eventos-hora').textContent  = d.eventosHora  || 0;
  document.getElementById('sensor-ir').textContent     = d.sensorIR ? '🚗 DETECTANDO' : '✅ LIBRE';
  document.getElementById('uptime-lbl').textContent    = 'Uptime: ' + formatUp(d.uptime || 0);
  const ms = d.msUltimaInvasion || 0;
  document.getElementById('ultima-det').textContent    = ms > 0 ? 'hace '+formatUp(ms/1000|0) : '---';
  document.getElementById('total-sos').textContent     = d.totalSos || 0;

  if (d.conteoHora) { conteoHora = d.conteoHora; renderChart(); }

  if (d.nuevaAlarma) {
    flashEl('alerta', 700);
    eventos.unshift({ uptime: d.uptime });
    if (eventos.length > 20) eventos.pop();
    renderHistorial();
  }
  if (d.nuevaSos && d.tipoSos) {
    flashEl('alerta-sos', 1300);
    eventosSos.unshift({ tipo: d.tipoSos, num: d.totalSos, uptime: d.uptime });
    if (eventosSos.length > 20) eventosSos.pop();
    document.getElementById('ultima-sos').textContent = d.tipoSos;
    renderSosList();
  }
}

function renderChart() {
  const max = Math.max(...conteoHora, 1);
  document.getElementById('chart').innerHTML =
    conteoHora.map((v,i) => {
      const h = Math.max(3,(v/max)*68);
      return `<div class="bar-wrap">
        <div class="bar" style="height:${h}px" title="${v}"></div>
        <div class="bar-lbl">${i}</div>
      </div>`;
    }).join('');
}

function renderHistorial() {
  const el = document.getElementById('historial-list');
  if (!eventos.length) { el.innerHTML='<p style="color:var(--muted);font-size:.8rem">Sin eventos aún...</p>'; return; }
  el.innerHTML = eventos.map(e =>
    `<div class="evento"><span>🚗 Vehículo detectado</span><span style="color:var(--muted)">+${formatUp(e.uptime|0)}</span></div>`
  ).join('');
}

const iconSos = { 'ACCIDENTE':'🚗', 'ATRACO':'🔫', 'EMERGENCIA MEDICA':'🏥' };
function renderSosList() {
  const el = document.getElementById('sos-list');
  if (!eventosSos.length) { el.innerHTML='<p style="color:var(--muted);font-size:.8rem">Sin emergencias aún...</p>'; return; }
  el.innerHTML = eventosSos.map(e =>
    `<div class="sos-item">
      <span class="sos-tipo">${iconSos[e.tipo]||'🆘'} ${e.tipo}</span>
      <span style="color:var(--muted)">#${e.num}</span>
      <span style="color:var(--muted)">+${formatUp(e.uptime|0)}</span>
    </div>`
  ).join('');
}

function flashEl(id, dur) {
  const el = document.getElementById(id);
  el.style.display = 'block';
  setTimeout(() => el.style.display='none', dur);
}

function formatUp(s) {
  if (s < 60)   return s+'s';
  if (s < 3600) return Math.floor(s/60)+'m '+(s%60)+'s';
  return Math.floor(s/3600)+'h '+Math.floor((s%3600)/60)+'m';
}

// ================================================================
// Tabs
// ================================================================
const TAB_IDS = ['monitor','tiempos','mensajes','buzzer','alarma','control'];

function showTab(id) {
  document.querySelectorAll('.tab').forEach((t,i) =>
    t.classList.toggle('active', TAB_IDS[i] === id));
  TAB_IDS.forEach(tid =>
    document.getElementById('tab-'+tid).classList.toggle('active', tid === id));
  if (id !== 'monitor') cargarConfigActual();
}

// ================================================================
// Cargar config desde ESP32
// ================================================================
async function cargarConfigActual() {
  try {
    const r = await fetch('/api/config');
    if (!r.ok) throw new Error('HTTP '+r.status);
    const d = await r.json();

    setVal('cfg-tRojo',           d.tRojo           ?? 6);
    setVal('cfg-tVerde',          d.tVerde          ?? 6);
    setVal('cfg-tAmarillo',       d.tAmarillo       ?? 3);
    setVal('cfg-msgRojo',         d.msgRojo         ?? '');
    setVal('cfg-msgVerde',        d.msgVerde        ?? '');
    setVal('cfg-msgAmarillo',     d.msgAmarillo     ?? '');
    setVal('cfg-beeps',           d.beeps           ?? 3);
    setVal('cfg-beepDuracion',    d.beepDuracion    ?? 200);
    setVal('cfg-beepPausa',       d.beepPausa       ?? 200);
    setVal('cfg-beepFrecuencia',  d.beepFrecuencia  ?? 1000);
    setVal('cfg-scrollVelocidad', d.scrollVelocidad ?? 4);
    setVal('cfg-alarmaBeeps',     d.alarmaBeeps     ?? 5);
    setVal('cfg-alarmaFrecuencia',d.alarmaFrecuencia?? 2500);
    setVal('cfg-alarmaCooldown',  d.alarmaCooldown  ?? 5);

    // Actualizar labels de rangos
    setSpan('val-beeps',    d.beeps           ?? 3);
    setSpan('val-beepFreq', d.beepFrecuencia  ?? 1000);
    setSpan('val-scroll',   d.scrollVelocidad ?? 4);
    setSpan('val-alBeeps',  d.alarmaBeeps     ?? 5);
    setSpan('val-alFreq',   d.alarmaFrecuencia?? 2500);

    // Contadores de texto
    actualizarLongitudes();
  } catch(e) {
    console.warn('No se pudo cargar config:', e.message);
  }
}

function setVal(id, v) {
  const el = document.getElementById(id);
  if (el) el.value = v;
}
function setSpan(id, v) {
  const el = document.getElementById(id);
  if (el) el.textContent = v;
}

function actualizarLongitudes() {
  ['msgRojo','msgVerde','msgAmarillo'].forEach(k => {
    const el = document.getElementById('cfg-'+k);
    const sp = document.getElementById('len-'+k);
    if (el && sp) {
      sp.textContent = el.value.length;
      el.oninput = () => sp.textContent = el.value.length;
    }
  });
}

// ================================================================
// Guardar campo individual
// ================================================================
async function guardarCampo(param, inputId, min, max, statusId) {
  const el  = document.getElementById(inputId);
  const val = parseFloat(el.value);
  if (isNaN(val) || val < min || val > max) {
    setStatus(statusId, `✗ Valor fuera de rango (${min}–${max})`, 'var(--red)');
    toast(`Valor inválido: debe estar entre ${min} y ${max}`, 'err');
    return;
  }
  await postConfig({ [param]: val }, statusId);
}

async function guardarMensaje(param, inputId, statusId) {
  const el  = document.getElementById(inputId);
  const val = el.value.toUpperCase().trim();
  if (val.length < 1 || val.length > 60) {
    setStatus(statusId, '✗ Entre 1 y 60 caracteres', 'var(--red)');
    toast('El mensaje debe tener entre 1 y 60 caracteres', 'err');
    return;
  }
  await postConfig({ [param]: val }, statusId);
}

async function guardarTiempos() {
  const tR = parseFloat(document.getElementById('cfg-tRojo').value);
  const tV = parseFloat(document.getElementById('cfg-tVerde').value);
  const tA = parseFloat(document.getElementById('cfg-tAmarillo').value);
  if (tR<1||tR>60||tV<1||tV>60||tA<1||tA>30) {
    toast('Verifica los rangos: Rojo/Verde 1-60s, Amarillo 1-30s', 'err');
    return;
  }
  await postConfig({ tRojo:tR, tVerde:tV, tAmarillo:tA }, 'st-tiempos-all');
}

async function postConfig(payload, statusId) {
  if (statusId) setStatus(statusId, 'Guardando...', 'var(--muted)');
  try {
    const r = await fetch('/api/config', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(payload)
    });
    const d = await r.json();
    if (d.ok) {
      if (statusId) setStatus(statusId, '✓ Guardado', 'var(--green)');
      toast('Guardado en flash ✓', 'ok');
      setTimeout(() => { if(statusId) setStatus(statusId,'',''); }, 4000);
    } else {
      if (statusId) setStatus(statusId, '✗ '+(d.error||'Error'), 'var(--red)');
      toast('Error: '+(d.error||'desconocido'), 'err');
    }
  } catch(e) {
    if (statusId) setStatus(statusId, '✗ Sin conexión', 'var(--red)');
    toast('Sin conexión con el ESP32', 'err');
  }
}

function setStatus(id, msg, color) {
  const el = document.getElementById(id);
  if (!el) return;
  el.textContent   = msg;
  el.style.color   = color;
}

// ================================================================
// Comandos de control
// ================================================================
async function enviarCmd(cmd) {
  const log = document.getElementById('cmd-log');
  const ts  = new Date().toLocaleTimeString();
  try {
    const r = await fetch('/api/command', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ cmd })
    });
    const d = await r.json();
    const cls = d.ok ? 'log-ok' : 'log-err';
    const msg = d.msg || d.error || 'OK';
    log.innerHTML = `<span class="${cls}">[${ts}] ${cmd} &rarr; ${msg}</span><br>` + log.innerHTML;
    toast(msg, d.ok ? 'ok' : 'err');
  } catch(e) {
    log.innerHTML = `<span class="log-err">[${ts}] ${cmd} &rarr; sin conexión</span><br>` + log.innerHTML;
    toast('Sin conexión con el ESP32', 'err');
  }
}

async function restaurarDefaults() {
  if (!confirm('¿Restaurar TODOS los valores a los valores de fábrica?\nEsta acción no se puede deshacer.')) return;
  await enviarCmd('defaults');
  await cargarConfigActual();
}

// ================================================================
// Toast
// ================================================================
let toastTimer;
function toast(msg, type) {
  const el = document.getElementById('toast');
  el.textContent = msg;
  el.className   = 'show '+(type||'ok');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => el.className='', 3000);
}

// ================================================================
// Init
// ================================================================
renderChart();
actualizarLongitudes();
conectar();
</script>
</body>
</html>
)rawhtml";

// ================================================================
// JSON de estado (WebSocket + /api/stats)
// ================================================================
String buildJsonEstado(bool nuevaAlarma, bool nuevaSos, const char* tipoSos) {
  StaticJsonDocument<600> doc;
  switch (estadoActual) {
    case ROJO:              doc["estado"] = "ROJO";              break;
    case VERDE:             doc["estado"] = "VERDE";             break;
    case VERDE_PARPADEANDO: doc["estado"] = "VERDE_PARPADEANDO"; break;
    case AMARILLO:          doc["estado"] = "AMARILLO";          break;
  }
  doc["totalEventos"]     = totalEventos;
  doc["eventosHora"]      = inversionesHora;
  doc["sensorIR"]         = (digitalRead(SENSOR_IR) == LOW);
  doc["uptime"]           = (int)(millis() / 1000);
  doc["msUltimaInvasion"] = tUltimaInvasion > 0 ? (int)(millis()-tUltimaInvasion) : 0;
  doc["nuevaAlarma"]      = nuevaAlarma;
  doc["totalSos"]         = totalEmergencias;
  doc["nuevaSos"]         = nuevaSos;
  doc["tipoSos"]          = tipoSos;
  JsonArray arr = doc.createNestedArray("conteoHora");
  for (int i = 0; i < 24; i++) arr.add(conteoHora[i]);
  String out; serializeJson(doc, out); return out;
}

// ================================================================
// JSON de configuración (GET /api/config)
// ================================================================
String buildJsonConfig() {
  StaticJsonDocument<512> doc;
  doc["tRojo"]            = (int)(cfg.tRojo    / 1000);
  doc["tVerde"]           = (int)(cfg.tVerde   / 1000);
  doc["tAmarillo"]        = (int)(cfg.tAmarillo/ 1000);
  doc["msgRojo"]          = cfg.msgRojo;
  doc["msgVerde"]         = cfg.msgVerde;
  doc["msgAmarillo"]      = cfg.msgAmarillo;
  doc["beeps"]            = cfg.beeps;
  doc["beepDuracion"]     = cfg.beepDuracion;
  doc["beepPausa"]        = cfg.beepPausa;
  doc["beepFrecuencia"]   = cfg.beepFrecuencia;
  doc["scrollVelocidad"]  = cfg.scrollVelocidad;
  doc["alarmaBeeps"]      = cfg.alarmaBeeps;
  doc["alarmaFrecuencia"] = cfg.alarmaFrecuencia;
  doc["alarmaCooldown"]   = (int)(cfg.alarmaCooldown / 1000);
  String out; serializeJson(doc, out); return out;
}

// ================================================================
// WEBSOCKET HANDLER
// ================================================================
void webSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  if (type == WStype_CONNECTED) {
    String json = buildJsonEstado(false, false, "");
    webSocket.sendTXT(num, json);
  }
}

void enviarEstadoWS(bool nuevaAlarma, bool nuevaSos, const char* tipoSos) {
  String json = buildJsonEstado(nuevaAlarma, nuevaSos, tipoSos);
  webSocket.broadcastTXT(json);
}

// ================================================================
// UDP → ESP8266
// ================================================================
void enviarAlertaUDP() {
  udp.beginPacket(ESP8266_IP, UDP_PORT);
  udp.print("ALARMA:" + String(totalEventos) + ":VEHICULO_EN_PASO");
  udp.endPacket();
  Serial.println("[UDP] Alerta IR enviada");
}

// ================================================================
// REST HANDLERS
// ================================================================
void manejarGetConfig() {
  webServer.sendHeader("Access-Control-Allow-Origin", "*");
  webServer.send(200, "application/json", buildJsonConfig());
}

void manejarPostConfig() {
  webServer.sendHeader("Access-Control-Allow-Origin", "*");
  if (!webServer.hasArg("plain")) {
    webServer.send(400, "application/json", "{\"ok\":false,\"error\":\"sin body\"}");
    return;
  }
  StaticJsonDocument<512> doc;
  if (deserializeJson(doc, webServer.arg("plain"))) {
    webServer.send(400, "application/json", "{\"ok\":false,\"error\":\"JSON invalido\"}");
    return;
  }

  bool guardado = false;

  // Tiempos
  if (doc.containsKey("tRojo"))     { int v=doc["tRojo"];     if(v>=1&&v<=60)  { cfg.tRojo    =(unsigned long)v*1000; guardado=true; } }
  if (doc.containsKey("tVerde"))    { int v=doc["tVerde"];    if(v>=1&&v<=60)  { cfg.tVerde   =(unsigned long)v*1000; guardado=true; } }
  if (doc.containsKey("tAmarillo")) { int v=doc["tAmarillo"]; if(v>=1&&v<=30)  { cfg.tAmarillo=(unsigned long)v*1000; guardado=true; } }

  // Mensajes
  auto setMsg = [&](const char* key, char* dest) {
    if (doc.containsKey(key)) {
      String s = doc[key].as<String>(); s.toUpperCase();
      if (s.length()>=1 && s.length()<=60) { s.toCharArray(dest, 61); guardado=true; }
    }
  };
  setMsg("msgRojo",     cfg.msgRojo);
  setMsg("msgVerde",    cfg.msgVerde);
  setMsg("msgAmarillo", cfg.msgAmarillo);

  // Buzzer
  if (doc.containsKey("beeps"))          { int v=doc["beeps"];         if(v>=1  &&v<=10)   { cfg.beeps=v;          guardado=true; } }
  if (doc.containsKey("beepDuracion"))   { int v=doc["beepDuracion"];  if(v>=50 &&v<=1000) { cfg.beepDuracion=v;   guardado=true; } }
  if (doc.containsKey("beepPausa"))      { int v=doc["beepPausa"];     if(v>=50 &&v<=1000) { cfg.beepPausa=v;      guardado=true; } }
  if (doc.containsKey("beepFrecuencia")) { int v=doc["beepFrecuencia"];if(v>=200&&v<=4000) { cfg.beepFrecuencia=v; guardado=true; } }

  // Scroll
  if (doc.containsKey("scrollVelocidad")) { int v=doc["scrollVelocidad"];if(v>=1&&v<=10){ cfg.scrollVelocidad=v; scrollPaso=calcularPaso(v); guardado=true; } }

  // Alarma IR
  if (doc.containsKey("alarmaBeeps"))       { int v=doc["alarmaBeeps"];      if(v>=1  &&v<=20)   { cfg.alarmaBeeps=v;              guardado=true; } }
  if (doc.containsKey("alarmaFrecuencia"))  { int v=doc["alarmaFrecuencia"]; if(v>=200&&v<=4000) { cfg.alarmaFrecuencia=v;         guardado=true; } }
  if (doc.containsKey("alarmaCooldown"))    { int v=doc["alarmaCooldown"];   if(v>=1  &&v<=30)   { cfg.alarmaCooldown=(unsigned long)v*1000; guardado=true; } }

  if (guardado) {
    guardarConfig();
    logSerial("[WEB] Config actualizada desde dashboard");
    webServer.send(200, "application/json", "{\"ok\":true}");
  } else {
    webServer.send(400, "application/json", "{\"ok\":false,\"error\":\"Sin parametros validos\"}");
  }
}

void manejarPostCommand() {
  webServer.sendHeader("Access-Control-Allow-Origin", "*");
  if (!webServer.hasArg("plain")) {
    webServer.send(400, "application/json", "{\"ok\":false,\"error\":\"sin body\"}");
    return;
  }
  StaticJsonDocument<128> doc;
  if (deserializeJson(doc, webServer.arg("plain"))) {
    webServer.send(400, "application/json", "{\"ok\":false,\"error\":\"JSON invalido\"}");
    return;
  }
  String cmd = doc["cmd"].as<String>();
  cmd.toLowerCase();

  if      (cmd=="pausa")  { pausado=true;  logSerial("[WEB] Pausado");
                            webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"Ciclo pausado\"}"); }
  else if (cmd=="resume") { pausado=false; tInicio=millis(); logSerial("[WEB] Reanudado");
                            webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"Ciclo reanudado\"}"); }
  else if (cmd=="rojo")    {
    if (!pausado) { webServer.send(200,"application/json","{\"ok\":false,\"error\":\"Pausa el ciclo primero\"}"); return; }
    activarRojo();   webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"ROJO activado\"}"); }
  else if (cmd=="verde")   {
    if (!pausado) { webServer.send(200,"application/json","{\"ok\":false,\"error\":\"Pausa el ciclo primero\"}"); return; }
    activarVerde();  webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"VERDE activado\"}"); }
  else if (cmd=="amarillo"){
    if (!pausado) { webServer.send(200,"application/json","{\"ok\":false,\"error\":\"Pausa el ciclo primero\"}"); return; }
    activarAmarillo();webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"AMARILLO activado\"}"); }
  else if (cmd=="buzzer")      { sonarBuzzerNB(); webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"Buzzer activado\"}"); }
  else if (cmd=="alarma_test") { activarAlarma(); webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"Alarma IR activada\"}"); }
  else if (cmd=="sos_1")  { activarEmergencia(1); webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"SOS ACCIDENTE\"}"); }
  else if (cmd=="sos_2")  { activarEmergencia(2); webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"SOS ATRACO\"}"); }
  else if (cmd=="sos_3")  { activarEmergencia(3); webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"SOS EMERGENCIA MEDICA\"}"); }
  else if (cmd=="defaults"){
    restaurarDefaults();
    webServer.send(200,"application/json","{\"ok\":true,\"msg\":\"Valores por defecto restaurados\"}"); }
  else {
    webServer.send(400,"application/json","{\"ok\":false,\"error\":\"Comando desconocido\"}"); }
}

// ================================================================
// WIFI AP
// ================================================================
void iniciarWiFi() {
  WiFi.mode(WIFI_AP);
  // AP sin contraseña — sin autenticación para que el captive portal
  // no bloquee el acceso al dashboard en Android/iOS
  WiFi.softAP(WIFI_SSID, NULL, 1, 0, 4);
  delay(500);
  esp_wifi_set_max_tx_power(40);
  Serial.print("[WiFi] AP IP: ");
  Serial.println(WiFi.softAPIP());
  Serial.println("[WiFi] SSID: " + String(WIFI_SSID));
  Serial.println("[WiFi] Dashboard: http://192.168.4.1");
}

void servirDashboard() {
  size_t len = strlen_P(DASHBOARD_HTML), chunk = 1024;
  webServer.setContentLength(len);
  webServer.send(200, "text/html", "");
  WiFiClient client = webServer.client();
  for (size_t sent = 0; sent < len; ) {
    size_t n = min(chunk, len-sent);
    char buf[1025];
    memcpy_P(buf, DASHBOARD_HTML+sent, n);
    buf[n] = '\0';
    client.print(buf);
    sent += n;
  }
}

void iniciarWebServer() {
  webServer.on("/",            HTTP_GET,  servirDashboard);
  webServer.on("/api/stats",   HTTP_GET,  [](){
    webServer.sendHeader("Access-Control-Allow-Origin","*");
    webServer.send(200,"application/json", buildJsonEstado(false,false,""));
  });
  webServer.on("/api/config",  HTTP_GET,  manejarGetConfig);
  webServer.on("/api/config",  HTTP_POST, manejarPostConfig);
  webServer.on("/api/command", HTTP_POST, manejarPostCommand);
  webServer.begin();
  webSocket.begin();
  webSocket.onEvent(webSocketEvent);
  udp.begin(UDP_PORT);
  Serial.println("[Web] Servidor iniciado en puerto 80 y WebSocket en 81");
}

// ================================================================
// SETUP
// ================================================================
void setup() {
  Serial.begin(115200);
  Serial.println("\n[BOOT] Semaforo IoT v9 — Sin Bluetooth");

  pinMode(LED_RED,    OUTPUT);
  pinMode(LED_GREEN,  OUTPUT);
  pinMode(LED_YELLOW, OUTPUT);
  pinMode(BUZZER,     OUTPUT);
  pinMode(SENSOR_IR,  INPUT);
  pinMode(BTN_SOS,    INPUT_PULLUP);
  apagarTodos();

  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println("[ERROR] Pantalla OLED no encontrada!");
    while (true);
  }
  display.clearDisplay();
  display.display();

  cargarConfig();

  // WiFi AP arranca solo — sin conflicto de Bluetooth
  iniciarWiFi();
  iniciarWebServer();

  // Tarea web en Core 0
  xTaskCreatePinnedToCore(tareaWeb, "tareaWeb", 8192, NULL, 1, NULL, 0);

  iniciarScroll("SEMAFORO IoT v9  CONECTA A: Semaforo_IoT  http://192.168.4.1");
  unsigned long t0 = millis();
  while (millis() - t0 < 3000) tickScroll();   // 3 s mostrando la IP

  activarRojo();
  tInicio = millis();
  Serial.println("[BOOT] Listo.");
}

// ================================================================
// TAREA WEB (Core 0)
// ================================================================
void tareaWeb(void* param) {
  for (;;) {
    webServer.handleClient();
    webSocket.loop();
    vTaskDelay(2 / portTICK_PERIOD_MS);
  }
}

// ================================================================
// LOOP PRINCIPAL (Core 1)
// ================================================================
unsigned long tUltimoWS = 0;

void loop() {
  tickAlarma();
  tickBuzzer();
  tickSosBuzzer();
  tickBotonSos();
  tickScroll();

  // WS periódico cada 1 s
  if (millis() - tUltimoWS >= 1000) {
    tUltimoWS = millis();
    enviarEstadoWS(false, false, "");
  }

  if (!pausado) {
    unsigned long ahora        = millis();
    unsigned long transcurrido = ahora - tInicio;

    switch (estadoActual) {

      case ROJO:
        if (alarmaEstado==ALARMA_INACTIVA && digitalRead(SENSOR_IR)==LOW)
          activarAlarma();
        if (transcurrido >= cfg.tRojo) {
          alarmaEstado = ALARMA_INACTIVA;
          activarVerde();
          tInicio = ahora;
        }
        break;

      case VERDE:
        if (transcurrido >= cfg.tVerde) {
          estadoActual   = VERDE_PARPADEANDO;
          parpadeoCount  = 0;
          parpadeoEstado = true;
          tParpadeo      = ahora;
          tInicio        = ahora;
          iniciarScroll(cfg.msgAmarillo);
        }
        break;

      case VERDE_PARPADEANDO:
        if (ahora - tParpadeo >= 500) {
          parpadeoEstado = !parpadeoEstado;
          digitalWrite(LED_GREEN, parpadeoEstado ? HIGH : LOW);
          tParpadeo = ahora;
          parpadeoCount++;
        }
        if (parpadeoCount >= 12) {
          digitalWrite(LED_GREEN, LOW);
          activarAmarillo();
          tInicio = ahora;
        }
        break;

      case AMARILLO:
        if (transcurrido >= cfg.tAmarillo) {
          sonarBuzzerNB();
          activarRojo();
          tInicio = ahora;
        }
        break;
    }
  }
}

// ================================================================
// ALARMA IR
// ================================================================
void activarAlarma() {
  alarmaEstado  = ALARMA_SONANDO;
  alarmaBeepNum = 0;
  alarmaBeepOn  = false;
  tAlarma       = millis();
  strncpy(msgAnterior, scrollTexto.c_str(), 60);
  iniciarScroll(MSG_ALARMA);
  registrarEvento();
  enviarEstadoWS(true, false, "");
  enviarAlertaUDP();
  logSerial("ALARMA IR — vehículo detectado. Total: " + String(totalEventos));
  ledcAttach(BUZZER, cfg.alarmaFrecuencia, 8);
}

void tickAlarma() {
  unsigned long ahora = millis();
  switch (alarmaEstado) {
    case ALARMA_INACTIVA: break;
    case ALARMA_SONANDO:
      if (alarmaBeepNum >= cfg.alarmaBeeps) {
        ledcWriteTone(BUZZER, 0); ledcDetach(BUZZER);
        iniciarScroll(msgAnterior);
        alarmaEstado = ALARMA_ENFRIANDO; tCooldownInicio = ahora; break;
      }
      if (!alarmaBeepOn) {
        ledcWriteTone(BUZZER, cfg.alarmaFrecuencia);
        alarmaBeepOn = true; tAlarma = ahora;
      } else if (ahora - tAlarma >= ALARMA_BEEP_ON_MS) {
        ledcWriteTone(BUZZER, 0);
        alarmaBeepOn = false; alarmaBeepNum++; tAlarma = ahora;
      }
      break;
    case ALARMA_ENFRIANDO:
      if (ahora - tCooldownInicio >= cfg.alarmaCooldown)
        alarmaEstado = ALARMA_INACTIVA;
      break;
  }
}

// ================================================================
// BUZZER SOS
// ================================================================
void iniciarSosBuzzer() {
  if (sosBuzzerActivo) return;
  ledcAttach(BUZZER, SOS_BEEP_FREQ, 8);
  ledcWriteTone(BUZZER, SOS_BEEP_FREQ);
  sosBuzzerActivo = true; sosBuzzerStep = 0; tSosBuzzer = millis();
}

void tickSosBuzzer() {
  if (!sosBuzzerActivo) return;
  unsigned long ahora = millis();
  unsigned long dur   = (sosBuzzerStep%2==0) ? SOS_BEEP_ON : SOS_BEEP_OFF;
  if (ahora - tSosBuzzer >= dur) {
    sosBuzzerStep++;
    if (sosBuzzerStep >= SOS_BEEP_NUM*2) {
      ledcWriteTone(BUZZER, 0); ledcDetach(BUZZER);
      sosBuzzerActivo = false; return;
    }
    ledcWriteTone(BUZZER, (sosBuzzerStep%2==0) ? SOS_BEEP_FREQ : 0);
    tSosBuzzer = ahora;
  }
}

// ================================================================
// EMERGENCIA SOS
// ================================================================
void activarEmergencia(int pulsos) {
  totalEmergencias++;
  const char* tipo = tipoEmergencia(pulsos);
  char msgSos[61];
  snprintf(msgSos, 61, "!!! SOS %s !!!", tipo);
  iniciarScroll(msgSos);
  iniciarSosBuzzer();

  // UDP al ESP8266
  udp.beginPacket(ESP8266_IP, UDP_PORT);
  udp.print("SOS:" + String(totalEmergencias) + ":" + String(tipo));
  udp.endPacket();

  logSerial("[SOS] #" + String(totalEmergencias) + " — " + String(tipo));

  enviarEstadoWS(false, true, tipo);
  sosCooldownActivo = true;
  tSosCooldown      = millis();
}

void tickBotonSos() {
  unsigned long ahora = millis();
  if (sosCooldownActivo) {
    if (ahora - tSosCooldown >= SOS_COOLDOWN_MS) sosCooldownActivo = false;
    return;
  }
  bool btnActual = digitalRead(BTN_SOS);
  if (sosBtnAnterior==HIGH && btnActual==LOW &&
      (ahora - tSosUltimoPulso >= SOS_DEBOUNCE_MS)) {
    tSosUltimoPulso = ahora;
    sosPulsaciones++;
    sosEsperandoMas = true;
    tSosVentana     = ahora;
  }
  sosBtnAnterior = btnActual;
  if (sosEsperandoMas && (ahora - tSosVentana >= SOS_VENTANA_MS)) {
    int p = sosPulsaciones;
    sosPulsaciones = 0; sosEsperandoMas = false;
    activarEmergencia(p);
  }
}

// ================================================================
// SCROLL OLED
// ================================================================
void iniciarScroll(const char* texto) {
  scrollTexto = String(texto);
  scrollAncho = scrollTexto.length() * SCROLL_CHAR_W;
  scrollX     = SCREEN_WIDTH;
  scrollPaso  = calcularPaso(cfg.scrollVelocidad);
}

void dibujarTextoScroll(int xInicio, int y) {
  display.setTextSize(2); display.setTextColor(WHITE);
  for (int i = 0; i < (int)scrollTexto.length(); i++) {
    int xc = xInicio + i*SCROLL_CHAR_W;
    if (xc+SCROLL_CHAR_W < 0) continue;
    if (xc >= SCREEN_WIDTH)   break;
    display.setCursor(xc, y);
    display.print(scrollTexto[i]);
  }
}

void tickScroll() {
  if (millis()-tScroll < (unsigned long)calcularIntervalo(cfg.scrollVelocidad)) return;
  tScroll = millis();
  display.clearDisplay();
  display.setTextWrap(false);
  dibujarIcono(estadoActual);
  dibujarTextoScroll(scrollX, SCROLL_Y);
  dibujarTextoScroll(scrollX+scrollAncho+24, SCROLL_Y);
  if (alarmaEstado==ALARMA_SONANDO) {
    display.setTextSize(1); display.setTextColor(WHITE);
    display.setCursor(116,2); display.print("!!!");
  }
  if (sosCooldownActivo) {
    display.setTextSize(1); display.setTextColor(WHITE);
    display.setCursor(100,2); display.print("SOS");
  }
  display.setTextSize(1); display.setTextColor(WHITE);
  display.setCursor(0, 56);  display.print("SOS:" + String(totalEmergencias));
  display.setCursor(64,56);  display.print("INV:" + String(totalEventos));
  display.display();
  scrollX -= scrollPaso;
  if (scrollX+scrollAncho < 0) scrollX = SCREEN_WIDTH;
}

void dibujarIcono(Estado e) {
  int cy=9, cx[]={10,24,38};
  display.fillCircle(cx[0],cy,ICONO_R,(e==ROJO)?WHITE:BLACK);
  display.drawCircle(cx[0],cy,ICONO_R,WHITE);
  display.fillCircle(cx[1],cy,ICONO_R,(e==AMARILLO||e==VERDE_PARPADEANDO)?WHITE:BLACK);
  display.drawCircle(cx[1],cy,ICONO_R,WHITE);
  display.fillCircle(cx[2],cy,ICONO_R,(e==VERDE||e==VERDE_PARPADEANDO)?WHITE:BLACK);
  display.drawCircle(cx[2],cy,ICONO_R,WHITE);
  display.drawFastHLine(0,18,SCREEN_WIDTH,WHITE);
}

// ================================================================
// CONTROL DEL SEMAFORO
// ================================================================
void apagarTodos() {
  digitalWrite(LED_RED,    LOW);
  digitalWrite(LED_GREEN,  LOW);
  digitalWrite(LED_YELLOW, LOW);
  digitalWrite(BUZZER,     LOW);
}

void activarRojo() {
  apagarTodos(); estadoActual=ROJO; digitalWrite(LED_RED,HIGH);
  iniciarScroll(cfg.msgRojo);
  logSerial("→ ROJO (" + String(cfg.tRojo/1000) + "s)");
  enviarEstadoWS(false,false,"");
}
void activarVerde() {
  apagarTodos(); estadoActual=VERDE; digitalWrite(LED_GREEN,HIGH);
  iniciarScroll(cfg.msgVerde);
  logSerial("→ VERDE (" + String(cfg.tVerde/1000) + "s)");
  enviarEstadoWS(false,false,"");
}
void activarAmarillo() {
  apagarTodos(); estadoActual=AMARILLO; digitalWrite(LED_YELLOW,HIGH);
  iniciarScroll(cfg.msgAmarillo);
  logSerial("→ AMARILLO (" + String(cfg.tAmarillo/1000) + "s)");
  enviarEstadoWS(false,false,"");
}

// ================================================================
// CONFIGURACION FLASH (NVS)
// ================================================================
void cargarConfig() {
  prefs.begin("semaforo", false);
  cfg.tRojo            = prefs.getULong ("tRojo",      cfg.tRojo);
  cfg.tVerde           = prefs.getULong ("tVerde",     cfg.tVerde);
  cfg.tAmarillo        = prefs.getULong ("tAmarillo",  cfg.tAmarillo);
  cfg.beeps            = prefs.getInt   ("beeps",      cfg.beeps);
  cfg.beepDuracion     = prefs.getInt   ("beepDur",    cfg.beepDuracion);
  cfg.beepPausa        = prefs.getInt   ("beepPausa",  cfg.beepPausa);
  cfg.beepFrecuencia   = prefs.getInt   ("beepFreq",   cfg.beepFrecuencia);
  cfg.scrollVelocidad  = prefs.getInt   ("scrollVel",  cfg.scrollVelocidad);
  cfg.alarmaBeeps      = prefs.getInt   ("alBeeps",    cfg.alarmaBeeps);
  cfg.alarmaFrecuencia = prefs.getInt   ("alFreq",     cfg.alarmaFrecuencia);
  cfg.alarmaCooldown   = prefs.getULong ("alCooldown", cfg.alarmaCooldown);
  prefs.getString("msgRojo",     cfg.msgRojo,     60);
  prefs.getString("msgVerde",    cfg.msgVerde,    60);
  prefs.getString("msgAmarillo", cfg.msgAmarillo, 60);
  prefs.end();
  logSerial("[NVS] Config cargada desde flash");
}

void guardarConfig() {
  prefs.begin("semaforo", false);
  prefs.putULong ("tRojo",      cfg.tRojo);
  prefs.putULong ("tVerde",     cfg.tVerde);
  prefs.putULong ("tAmarillo",  cfg.tAmarillo);
  prefs.putInt   ("beeps",      cfg.beeps);
  prefs.putInt   ("beepDur",    cfg.beepDuracion);
  prefs.putInt   ("beepPausa",  cfg.beepPausa);
  prefs.putInt   ("beepFreq",   cfg.beepFrecuencia);
  prefs.putInt   ("scrollVel",  cfg.scrollVelocidad);
  prefs.putInt   ("alBeeps",    cfg.alarmaBeeps);
  prefs.putInt   ("alFreq",     cfg.alarmaFrecuencia);
  prefs.putULong ("alCooldown", cfg.alarmaCooldown);
  prefs.putString("msgRojo",    cfg.msgRojo);
  prefs.putString("msgVerde",   cfg.msgVerde);
  prefs.putString("msgAmarillo",cfg.msgAmarillo);
  prefs.end();
  logSerial("[NVS] Config guardada en flash");
}

void restaurarDefaults() {
  cfg = {
    6000, 6000, 3500,
    "DETENGASE TE ESPERAN EN CASA",
    "SIGA CON PRECAUCION",
    "PRECAUCION ZONA ESCOLAR",
    3, 200, 200, 1000, 4,
    5, 2500, 5000
  };
  guardarConfig();
  logSerial("[NVS] Valores por defecto restaurados");
}
