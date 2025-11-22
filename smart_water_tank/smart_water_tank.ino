#include <WiFi.h>
#include <WebServer.h>
#include <LiquidCrystal_I2C.h>

// ====== USER CONFIG =======
const char* WIFI_SSID = "খুব স্লো!🥹";
const char* WIFI_PASS = "Akash@(66*99)";

const float TANK_HEIGHT_CM = 18.40; // আপনার দেয়া ট্যাংক উচ্চতা
const int DIST_READ_INTERVAL_MS = 1000; // distance reading interval

// ====== PINS (change if needed) =========
const int TRIG_PIN = 5;
const int ECHO_PIN = 18;
const int RELAY_PIN = 14;
const int BUZZER_PIN = 4;
const int FLOAT_PIN = 15; // float switch (use INPUT_PULLUP style)
const int MODE_BUTTON_PIN = 13; // toggle auto/manual
const int MANUAL_BUTTON_PIN = 12; // manual pump toggle

// LCD I2C
LiquidCrystal_I2C lcd(0x27, 16, 2);

// Web server
WebServer server(80);

// State variables
volatile bool isAutoMode = true;
volatile bool pumpState = false; // true = ON
float lastDistance = 0.0;
float lastLevel = 0.0;
bool floatIsOn = false; // true = float pressed (meaning water reached float)
unsigned long lastDistanceMillis = 0;

// pump runtime tracking
unsigned long pumpStartMillis = 0;
unsigned long pumpTotalRunMillis = 0;

// Debounce for buttons
unsigned long lastModeBtnMillis = 0;
unsigned long lastManualBtnMillis = 0;
const unsigned long debounceDelay = 200; // ms

// WiFi status and display timing
bool wifiConnected = false;
unsigned long showIPUntil = 0; // millis until which IP/web address is shown on LCD
unsigned long startupUntil = 0; // initial startup "Starting..." duration

// thresholds
const float PUMP_ON_LEVEL = 20.0;  // turn ON when <= 20%
const float PUMP_OFF_LEVEL = 100.0; // turn OFF when >= 80%

// For event-beep control (avoid repeated beeps)
unsigned long lastEventBeepMillis = 0;
const unsigned long eventBeepCooldown = 3000; // 3s cooldown to avoid repeated beeps

// Function prototypes
float readUltrasonicCM();
float calcLevelPercent(float distance_cm);
void setPump(bool on, bool fromAuto=false);
void beepOnEvent(bool pumpOn); // beep pattern for ON/OFF
void handleRoot();
void handleStatus();
void handleControl();
void readButtons();
void updateLCD();

void setup() {
  Serial.begin(115200);
  delay(100);

  // Pins
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  pinMode(RELAY_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(FLOAT_PIN, INPUT_PULLUP); // float switch to GND when closed
  pinMode(MODE_BUTTON_PIN, INPUT_PULLUP);
  pinMode(MANUAL_BUTTON_PIN, INPUT_PULLUP);

  // Ensure relay and buzzer off initially
  // assume relay active LOW; set OFF (HIGH)
  digitalWrite(RELAY_PIN, HIGH);
  digitalWrite(BUZZER_PIN, LOW);

  // LCD
  lcd.init();
  lcd.backlight();
  lcd.clear();
  lcd.setCursor(0,0);
  lcd.print("Smart Water Tank");
  lcd.setCursor(0,1);
  lcd.print("Starting...");
  startupUntil = millis() + 2000; // show for 2 seconds

  // WiFi connect (attempt) - show connecting on LCD
  delay(2000);
  lcd.clear();
  lcd.setCursor(0,0);
  lcd.print("WiFi connecting");
  lcd.setCursor(0,1);
  lcd.print("Please wait...");

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long wifiStart = millis();
  // try for up to 8 seconds
  while (millis() - wifiStart < 8000) {
    if (WiFi.status() == WL_CONNECTED) break;
    delay(1000);
  }
  wifiConnected = (WiFi.status() == WL_CONNECTED);
  if (wifiConnected) {
    Serial.print("WiFi connected. IP: ");
    Serial.println(WiFi.localIP());
    // show IP and web address on LCD for 5 seconds
    lcd.clear();
    lcd.setCursor(0,0);
    lcd.print("Connected");
    lcd.setCursor(0,1);
    String ipLine = WiFi.localIP().toString();
    lcd.print("IP:");
    lcd.print(ipLine);
    Serial.print("Open: http://");
    Serial.print(WiFi.localIP());
    Serial.println("/");
    showIPUntil = millis() + 5000;
  } else {
    Serial.println("WiFi not connected, will use local-only.");
    lcd.clear();
    lcd.setCursor(0,0);
    lcd.print("WiFi failed");
    lcd.setCursor(0,1);
    lcd.print("Using offline");
    showIPUntil = millis() + 3000;
  }

  // Web endpoints
  server.on("/", handleRoot);
  server.on("/status", handleStatus);
  server.on("/control", HTTP_POST, handleControl);
  server.begin();

  // initial pump state off
  setPump(false, false);

  // allow a small pause before loop
  delay(200);
  updateLCD();
}

void loop() {
  server.handleClient();

  unsigned long now = millis();

  // show IP/web address for initial seconds if WiFi connected
  if (showIPUntil > now) {
    // do nothing special here; LCD already updated in setup; but keep server running
  } else {
    // regular periodic distance read & control
    if (now - lastDistanceMillis >= DIST_READ_INTERVAL_MS) {
      lastDistanceMillis = now;
      lastDistance = readUltrasonicCM();
      lastLevel = calcLevelPercent(lastDistance);
      floatIsOn = (digitalRead(FLOAT_PIN) == LOW); // assuming float closes to GND when full

      // Auto-mode controller logic (with hysteresis)
      if (isAutoMode) {
        // Priority: if float indicates full -> ensure pump OFF
        if (floatIsOn) {
          if (pumpState) setPump(false, true);
        } else {
          // use level thresholds
          if (lastLevel >= PUMP_OFF_LEVEL) {
            if (pumpState) setPump(false, true);
          } else if (lastLevel <= PUMP_ON_LEVEL) {
            if (!pumpState) setPump(true, true);
          } else {
            // between thresholds: do nothing (hysteresis keeps current pumpState)
          }
        }
      }

      // Update pumpTotalRunMillis while pump is ON
      if (pumpState) {
        // running but don't override stored total: just compute current run = total + (now-start)
        // We'll compute runtime in handleStatus dynamically.
      }

      updateLCD();
      // Print WiFi connection status to Serial as required
      if (WiFi.status() == WL_CONNECTED && !wifiConnected) {
        wifiConnected = true;
        Serial.print("WiFi connected. IP: ");
        Serial.println(WiFi.localIP());
      } else if (WiFi.status() != WL_CONNECTED && wifiConnected) {
        wifiConnected = false;
        Serial.println("WiFi disconnected.");
      }
      // show periodic serial status
      Serial.printf("Distance: %.2f cm, Level: %.1f%%, Pump: %s, Mode: %s, Float: %s\n",
                    lastDistance, lastLevel,
                    pumpState ? "ON" : "OFF",
                    isAutoMode ? "Auto" : "Manual",
                    floatIsOn ? "ON" : "OFF");
    }
  }

  readButtons();

  // small delay to avoid busy-looping
  delay(10);
}

// ======= Functions =======

float readUltrasonicCM() {
  // Send 10us pulse to trigger
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  // read echo pulse
  long duration = pulseIn(ECHO_PIN, HIGH, 30000); // timeout 30ms
  if (duration == 0) {
    // timeout; return a large distance (treat as empty)
    return TANK_HEIGHT_CM + 5.0;
  }
  // sound speed -> distance (cm) = (duration / 2) / 29.1
  float distanceCm = (duration / 2.0) / 29.1;
  return distanceCm;
}

float calcLevelPercent(float distance_cm) {
  if (distance_cm <= 0.0) return 100.0;
  float level = (1.0 - (distance_cm / TANK_HEIGHT_CM)) * 100.0;
  if (level > 100.0) level = 100.0;
  if (level < 0.0) level = 0.0;
  return level;
}

void setPump(bool on, bool fromAuto) {
  // apply change only if different
  if (pumpState == on) return;
  pumpState = on;
  // Relay assumed active LOW. If your relay is active HIGH change this line.
  digitalWrite(RELAY_PIN, on ? LOW : HIGH);
  updateLCD();
  Serial.printf("Pump set to %s (fromAuto=%d)\n", on ? "ON":"OFF", fromAuto ? 1:0);

  // track runtime
  if (on) {
    // start counting
    pumpStartMillis = millis();
  } else {
    // stop and accumulate
    if (pumpStartMillis != 0) {
      pumpTotalRunMillis += (millis() - pumpStartMillis);
      pumpStartMillis = 0;
    }
  }

  // beep pattern on event (do not spam)
  if (millis() - lastEventBeepMillis > eventBeepCooldown) {
    beepOnEvent(on);
    lastEventBeepMillis = millis();
  }
}

void beepOnEvent(bool pumpOn) {
  // Simple blocking beep patterns (short, infrequent) to indicate pump ON/OFF
  if (pumpOn) {
    // Pump ON -> three short beeps
    for (int i=0;i<3;i++){
      digitalWrite(BUZZER_PIN, HIGH);
      delay(120);
      digitalWrite(BUZZER_PIN, LOW);
      delay(80);
    }
  } else {
    // Pump OFF -> two short beeps
    for (int i=0;i<2;i++){
      digitalWrite(BUZZER_PIN, HIGH);
      delay(150);
      digitalWrite(BUZZER_PIN, LOW);
      delay(100);
    }
  }
}

// New, nicer web page (responsive, colorful) served from PROGMEM to save RAM
const char index_html[] PROGMEM = R"rawliteral(
<!doctype html>
<html>
<head>
  <meta name="viewport" content="width=device-width,initial-scale=1"/>
  <title>Smart Water Tank</title>
  <style>
    :root{
      --bg:#0f1724;
      --card:#0b1220;
      --accent:#16a34a;
      --warn:#f59e0b;
      --danger:#ef4444;
      --muted:#94a3b8;
      --glass: rgba(255,255,255,0.03);
    }
    body{font-family:Arial,Helvetica,sans-serif;background:linear-gradient(180deg,#071124 0%, #082033 100%);color:#e6eef8;margin:0;padding:18px;}
    .wrap{max-width:760px;margin:0 auto;}
    header{display:flex;align-items:center;justify-content:space-between;margin-bottom:14px;}
    h1{font-size:18px;margin:0;color:#fff;}
    .card{background:var(--card);border-radius:10px;padding:14px;box-shadow:0 6px 18px rgba(2,6,23,0.6);margin-bottom:12px;}
    .status-row{display:flex;gap:10px;flex-wrap:wrap;}
    .stat{flex:1;min-width:150px;padding:10px;border-radius:8px;background:var(--glass);text-align:center;}
    .stat .label{font-size:12px;color:var(--muted);}
    .stat .value{font-size:18px;margin-top:6px;}
    .bar{height:18px;background:#0b1220;border-radius:10px;overflow:hidden;margin-top:8px;border:1px solid rgba(255,255,255,0.03);}
    .fill{height:100%;width:0%;background:linear-gradient(90deg,var(--danger),var(--warn),var(--accent));transition:width .8s ease;}
    .controls{display:flex;gap:10px;flex-wrap:wrap;margin-top:12px;}
    button{padding:10px 12px;border-radius:8px;border:0;background:#0ea5a4;color:#021018;font-weight:600;cursor:pointer;}
    .btn-red{background:var(--danger);color:#fff;}
    .btn-yellow{background:var(--warn);color:#000;}
    .small{font-size:13px;padding:8px 10px;}
    footer{font-size:12px;color:var(--muted);margin-top:8px;text-align:center;}
    .mode-pill{display:inline-block;padding:6px 10px;border-radius:999px;background:#082033;color:var(--muted);font-weight:700;}
    /* dynamic colors */
    .level-low{background:linear-gradient(90deg,var(--danger),#f97316);}
    .level-mid{background:linear-gradient(90deg,#f97316,var(--warn));}
    .level-high{background:linear-gradient(90deg,var(--accent),#7ee787);}
    .big{font-size:28px;font-weight:700;}
    @media (max-width:480px){
      .stat .value{font-size:16px;}
      button{flex:1;}
    }
  </style>
</head>
<body>
  <div class="wrap">
    <header>
      <h1>Smart Water Tank Level Indicator</h1>
      <div id="ip" class="mode-pill">--</div>
    </header>

    <div class="card">
      <div class="status-row">
        <div class="stat">
          <div class="label">Water Level</div>
          <div id="levelVal" class="value big">-- %</div>
          <div class="bar"><div id="levelBar" class="fill" style="width:0%"></div></div>
        </div>

        <div class="stat">
          <div class="label">Distance</div>
          <div id="distVal" class="value">-- cm</div>
          <div style="height:8px"></div>
        </div>

        <div class="stat">
          <div class="label">Pump</div>
          <div id="pumpVal" class="value">--</div>
          <div id="pumpRun" style="font-size:12px;color:#9fb0c9;margin-top:6px">Run: -- s</div>
        </div>

        <div class="stat">
          <div class="label">Mode / Float</div>
          <div id="modeVal" class="value">--</div>
          <div id="floatVal" style="font-size:12px;color:#9fb0c9;margin-top:6px">Float: --</div>
        </div>
      </div>

      <div class="controls">
        <button onclick="toggleMode()" id="btnMode">Auto/Manual</button>
        <button onclick="togglePump()" id="btnPump" class="btn-yellow small">Pump (Manual)</button>
        <button onclick="refreshNow()" class="small">Refresh</button>
      </div>

      <div style="margin-top:10px;color:#9fb0c9;font-size:13px">
        Note: Ensure your phone is on same WiFi as the ESP32. Auto mode obeys thresholds.
      </div>
    </div>

    <div class="card" id="logCard" style="display:none;">
      <div style="font-size:14px;font-weight:700;margin-bottom:6px">Logs</div>
      <pre id="logArea" style="max-height:120px;overflow:auto;color:#cfe9ff;background:transparent;border:0;padding:0"></pre>
    </div>

    <footer>Designed by SmarWaterTank || Live updates every 1.5s</footer>
  </div>

  <script>
    let ipShown = false;
    async function getStatus(){
      try {
        let res = await fetch('/status');
        if(!res.ok) throw new Error('Server error '+res.status);
        let j = await res.json();
        // update DOM
        document.getElementById('levelVal').innerText = j.level.toFixed(1) + ' %';
        document.getElementById('distVal').innerText = j.distance.toFixed(2) + ' cm';
        document.getElementById('pumpVal').innerText = j.pump ? 'ON' : 'OFF';
        document.getElementById('modeVal').innerText = j.auto ? 'Auto' : 'Manual';
        document.getElementById('floatVal').innerText = j.float ? 'ON' : 'OFF';
        document.getElementById('pumpRun').innerText = 'Run: ' + (j.runtime|0) + ' s';
        // progress bar and color
        let pct = Math.min(Math.max(j.level, 0), 100);
        let bar = document.getElementById('levelBar');
        bar.style.width = pct + '%';
        bar.className = 'fill ' + (pct < 25 ? 'level-low' : (pct < 80 ? 'level-mid' : 'level-high'));
        // IP display once
        if(!ipShown && j.ip && j.ip.length>0){
          document.getElementById('ip').innerText = j.ip;
          ipShown = true;
        }
        // enable/disable manual pump button depending on mode
        let btnPump = document.getElementById('btnPump');
        if(j.auto) {
          btnPump.disabled = true;
          btnPump.style.opacity = 0.6;
        } else {
          btnPump.disabled = false;
          btnPump.style.opacity = 1.0;
        }
      } catch(e) {
        console.log('status err', e);
        // show offline
        document.getElementById('ip').innerText = 'offline';
      }
    }

    async function toggleMode(){
      try {
        await fetch('/control', {method:'POST', headers: {'Content-Type':'application/x-www-form-urlencoded'}, body: 'action=toggle_mode'});
        await getStatus();
      } catch(e) { console.error(e); }
    }
    async function togglePump(){
      try {
        await fetch('/control', {method:'POST', headers: {'Content-Type':'application/x-www-form-urlencoded'}, body: 'action=toggle_pump'});
        await getStatus();
      } catch(e) { console.error(e); }
    }
    function refreshNow(){ getStatus(); }
    function copyIP(){
      let txt = document.getElementById('ip').innerText;
      navigator.clipboard && navigator.clipboard.writeText(txt).then(()=> alert('IP copied: '+txt));
    }

    setInterval(getStatus,1500);
    getStatus();
  </script>
</body>
</html>
)rawliteral";

void handleRoot() {
  server.send_P(200, "text/html", index_html);
}

void handleStatus() {
  // compute runtime in seconds: pumpTotalRunMillis + (currently running)
  unsigned long runtimeMs = pumpTotalRunMillis;
  if (pumpState && pumpStartMillis != 0) {
    runtimeMs += (millis() - pumpStartMillis);
  }
  unsigned long runtimeSec = runtimeMs / 1000UL;

  String out = "{";
  out += "\"ip\":\"";
  String ip = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : String("");
  out += ip;
  out += "\",";
  out += "\"level\":"+String(lastLevel,2)+",";
  out += "\"distance\":"+String(lastDistance,2)+",";
  out += "\"pump\":"+(pumpState?String("true"):String("false"))+",";
  out += "\"auto\":"+(isAutoMode?String("true"):String("false"))+",";
  out += "\"float\":"+(floatIsOn?String("true"):String("false"))+",";
  out += "\"runtime\":"+String(runtimeSec);
  out += "}";
  server.send(200, "application/json", out);
}

void handleControl() {
  String body = "";
  if (server.hasArg("plain")) body = server.arg("plain");
  else if (server.hasArg("action")) body = server.arg("action");
  else body = server.arg(0);

  if (body.indexOf("toggle_mode") >= 0) {
    isAutoMode = !isAutoMode;
    server.send(200, "text/plain", isAutoMode ? "Auto":"Manual");
    updateLCD();
    return;
  } else if (body.indexOf("toggle_pump") >= 0) {
    if (!isAutoMode) {
      setPump(!pumpState, false);
      server.send(200, "text/plain", pumpState ? "ON":"OFF");
    } else {
      server.send(200, "text/plain", "Ignored (Auto mode)");
    }
    return;
  }
  server.send(400, "text/plain", "Unknown");
}

void readButtons() {
  // Mode button (toggle)
  if (digitalRead(MODE_BUTTON_PIN) == LOW) {
    if (millis() - lastModeBtnMillis > debounceDelay) {
      isAutoMode = !isAutoMode;
      Serial.printf("Mode toggled: now %s\n", isAutoMode ? "Auto":"Manual");
      lastModeBtnMillis = millis();
      updateLCD();
    }
  }

  // Manual button (toggle pump in manual mode)
  if (digitalRead(MANUAL_BUTTON_PIN) == LOW) {
    if (millis() - lastManualBtnMillis > debounceDelay) {
      if (!isAutoMode) {
        setPump(!pumpState, false);
      }
      lastManualBtnMillis = millis();
    }
  }
}

void updateLCD() {
  lcd.clear();

  // If we are still in initial show-IP period, show IP / site
  if (showIPUntil > millis() && wifiConnected) {
    lcd.setCursor(0,0);
    lcd.print("IP:");
    lcd.print(WiFi.localIP().toString().substring(0,15)); // fit 16 chars
    lcd.setCursor(0,1);
    lcd.print("http://");
    lcd.print(WiFi.localIP().toString().substring(0,6)); // truncated
    return;
  }

  // Normal runtime display: line1 -> distance + level, line2 -> P: ON/OFF M:AUT/ MAN L:ON/OFF
  char line1[17], line2[17];
  snprintf(line1, 17, "Lvl:%5.1f%% D:%4.1fcm", lastLevel, lastDistance);
  snprintf(line2, 17, "P:%s M:%s F:%s",
           pumpState ? "ON " : "OFF",
           isAutoMode ? "AUTO" : "MANL",
           floatIsOn ? "ON" : "OFF");
  lcd.setCursor(0,0); lcd.print(line1);
  lcd.setCursor(0,1); lcd.print(line2);
}
