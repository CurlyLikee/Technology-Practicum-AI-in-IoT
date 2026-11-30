#include <Arduino.h>                                                                    // базова бібліотека функцій мікроконтролера
#include <WiFi.h>                                                                       // модуль бездротового мережевого підключення
#include <WebServer.h>                                                                  // локальний веб сервер графічної панелі резервуара
#include "ai_leak_detector.h"                                                           // модуль штучного інтелекту детекції витоків води

#define PIN_TRIG 5                                                                      // лінія генерації імпульсу ультразвукового радара
#define PIN_ECHO 18                                                                     // лінія прийому відбитого сигналу далекоміра
#define PIN_RELAY_PUMP 19                                                               // лінія керування силовим реле свердловинного насоса
#define PIN_LED_ALERT 23                                                                // індикатор попередження про порожній або повний бак

const char* WIFI_SSID = "Wokwi-GUEST";                                                  // назва бездротової точки доступу симулятора
const char* WIFI_PASS = "";                                                             // пароль підключення до бездротової мережі

WebServer server(80);                                                                   // об єкт локального веб сервера на стандартному порту
WaterLeakAiDetector aiTank;                                                             // екземпляр моделі штучного інтелекту резервуара
WaterTankAiReport currentAi;                                                            // структура поточних розрахунків рівня та витоків

bool pumpRelayActive = false;                                                           // поточний стан реле свердловинного насоса
bool manualPumpMode = false;                                                            // прапорець режиму ручного керування насосом
bool alertLedState = false;                                                             // поточний стан аварійного світлодіода бака
TankRiskState prevTankState = TANK_OPTIMAL;                                             // попередній стан бака для фіксації переходів
unsigned long lastSensorMs = 0;                                                         // мітка часу останнього опитування ультразвуку
unsigned long lastSerialTableMs = 0;                                                    // мітка часу виводу таблиці телеметрії у консоль

void logEvent(const char* category, const char* message) {                              // вивід датованої події у послідовний порт
  unsigned long totalSec = millis() / 1000;                                             // переведення часу роботи системи у секунди
  unsigned long minutes = totalSec / 60;                                                // обчислення кількості повних хвилин
  unsigned long seconds = totalSec % 60;                                                // обчислення залишку секунд
  char stamp[16];                                                                       // буфер форматування часової позначки
  snprintf(stamp, sizeof(stamp), "[%02lu:%02lu]", minutes, seconds);                    // формування рядка хвилин та секунд
  Serial.print(stamp);                                                                  // друк часової позначки з лівого краю
  Serial.print(" [");                                                                   // друк відкриваючої дужки категорії
  Serial.print(category);                                                               // вивід назви функціональної підсистеми
  Serial.print("] ");                                                                   // друк закриваючої дужки з пробілом
  Serial.println(message);                                                              // вивід текстового опису зареєстрованої події
}                                                                                       // завершення функції журналювання подій

float readUltrasonicCm() {                                                              // вимірювання відстані до поверхні води радаром
  digitalWrite(PIN_TRIG, LOW);                                                          // скидання лінії запуску ультразвукового імпульсу
  delayMicroseconds(2);                                                                 // коротка пауза стабілізації перед випромінюванням
  digitalWrite(PIN_TRIG, HIGH);                                                         // подача керуючого імпульсу на випромінювач радара
  delayMicroseconds(10);                                                                // утримання високого рівня десять мікросекунд
  digitalWrite(PIN_TRIG, LOW);                                                          // завершення генерації зондуючого імпульсу
  long duration = pulseIn(PIN_ECHO, HIGH, 25000);                                       // вимірювання тривалості луни з захисним таймаутом
  if (duration <= 0) {                                                                  // перевірка відсутності відбитого сигналу радара
    return currentAi.filteredDistCm;                                                    // повернення попередньої згладженої дистанції
  }                                                                                     // завершення перевірки коректності луни
  return (float)duration * 0.0343f * 0.5f;                                              // перерахунок часу проходження хвилі у сантиметри
}                                                                                       // завершення функції опитування ультразвукового сенсора

void applyActuators() {                                                                 // автоматичне керування реле насоса та світлодіодом
  if (!manualPumpMode) {                                                                // перевірка активності автоматичного режиму
    if (!pumpRelayActive && currentAi.levelPercent <= 20.0f) {                          // умова автоматичного запуску насоса при осушенні
      pumpRelayActive = true;                                                           // активація прапорця свердловинного насоса
      digitalWrite(PIN_RELAY_PUMP, HIGH);                                               // замикання силового реле свердловинного насоса
      logEvent("PUMP_AUTO", "Low water level: Borehole pump started");                  // запис у журнал про старт закачування води
    } else if (pumpRelayActive && currentAi.levelPercent >= 90.0f) {                    // умова автоматичної зупинки насоса при наповненні
      pumpRelayActive = false;                                                          // скидання прапорця свердловинного насоса
      digitalWrite(PIN_RELAY_PUMP, LOW);                                                // розмикання силового реле свердловинного насоса
      logEvent("PUMP_AUTO", "Tank filled to 90 pct: Borehole pump stopped");            // запис у журнал про завершення закачування
    }                                                                                   // завершення логіки гістерезису свердловинного насоса
  }                                                                                     // завершення блоку автоматичного керування насосом

  bool needLed = (currentAi.criticalAlert || currentAi.leakDetected);                   // визначення умови світіння аварійного індикатора
  if (needLed != alertLedState) {                                                       // перевірка зміни стану світлодіода попередження
    alertLedState = needLed;                                                            // оновлення поточного статусу аварійного світлодіода
    digitalWrite(PIN_LED_ALERT, alertLedState ? HIGH : LOW);                            // перемикання лінії світлодіода попередження
    if (alertLedState) {                                                                // перевірка переходу світлодіода в активний стан
      logEvent("ALERT_LED", "Warning LED ON: Critical bound or pipe leak");             // запис у журнал про увімкнення світлодіода тривоги
    } else {                                                                            // гілка повернення рівня та герметичності у норму
      logEvent("ALERT_LED", "Warning LED OFF: Tank level within safe range");           // запис у журнал про вимкнення світлодіода тривоги
    }                                                                                   // завершення логування перемикання світлодіода
  }                                                                                     // завершення перевірки стану аварійного індикатора

  if (currentAi.state != prevTankState) {                                               // перевірка зміни класифікованого стану моделі
    prevTankState = currentAi.state;                                                    // збереження нового стану системи водопостачання
    logEvent("AI_TANK", currentAi.llmTaskSpec);                                         // вивід рекомендації штучного інтелекту у журнал
  }                                                                                     // завершення перевірки зміни стану моделі
}                                                                                       // завершення функції керування виконавчими вузлами

void handleWebDashboard() {                                                             // формування веб інтерфейсу з графічною шкалою бака
  String html = "<!DOCTYPE html><html><head><meta charset='utf-8'>";                    // початок веб документа панелі моніторингу резервуара
  html += "<meta http-equiv='refresh' content='2'>";                                    // автоматичне оновлення веб сторінки кожні дві секунди
  html += "<title>Smart Water Reservoir</title>";                                       // заголовок вкладки браузера системи водопостачання
  html += "<style>body{font-family:Arial;background:#eef3f7;text-align:center;}";       // оформлення світлого фону та шрифту веб панелі
  html += ".card{background:#fff;max-width:460px;margin:20px auto;padding:20px;";       // стилізація центральної картки стану резервуара
  html += "border-radius:12px;box-shadow:0 4px 12px rgba(0,0,0,0.1);}";                 // закруглення кутів та тінь контейнера панелі
  html += ".bar{background:#dde5ed;border-radius:10px;height:28px;overflow:hidden;}";   // стиль фонової рамки графічного індикатора рівня
  html += ".fill{background:#1976d2;height:100%;}";                                     // синя заливка графічної шкали заповнення бака
  html += ".spec{background:#e3f2fd;padding:10px;border-radius:8px;margin-top:12px;}";  // стиль блоку інженерної рекомендації моделі
  html += ".btn{display:inline-block;margin:6px;padding:8px 14px;color:#fff;";          // базовий стиль кнопок керування режимом насоса
  html += "background:#1565c0;border-radius:6px;text-decoration:none;}</style></head>"; // завершення таблиці стилів веб інтерфейсу
  html += "<body><div class='card'><h2>Intelligent Water Reservoir Monitor</h2>";       // відкриття картки та вивід назви системи
  html += "<p>Water Level: <b>" + String(currentAi.levelPercent, 1) + " %</b> (";       // вивід точного відсотка заповнення резервуара
  html += String(currentAi.volumeLiters, 0) + " L)</p><div class='bar'>";               // вивід об єму в літрах та відкриття шкали
  html += "<div class='fill' style='width:" + String((int)currentAi.levelPercent);      // встановлення ширини заливки пропорційно рівню води
  html += "%;'></div></div>";                                                           // закриття графічного індикатора рівня бака
  html += "<p>Radar Distance: <b>" + String(currentAi.filteredDistCm, 1) + " cm</b>";   // вивід згладженої відстані від радара до води
  html += " | Pump Relay: <b>" + String(pumpRelayActive ? "ON" : "OFF") + "</b></p>";   // вивід поточного стану силового реле насоса
  html += "<p>Night Drop Rate: <b>" + String(currentAi.dropRatePctPerMin, 2);           // вивід швидкості нічного спаду рівня води
  html += " %/min</b> | Leak Loss: <b>" + String(currentAi.estLeakLitersPerHour, 1);    // вивід розрахункових втрат води через витік
  html += " L/h</b></p><p>AI Status: <b>";                                              // підпис класифікованого статусу безпеки бака
  html += String(aiTank.getStateTitle(currentAi.state)) + "</b> | Warning LED: <b>";    // вивід назви стану та мітки аварійного світлодіода
  html += String(alertLedState ? "ACTIVE" : "OFF") + "</b></p>";                        // вивід стану світлодіода граничного рівня
  html += "<div><a class='btn' href='/pump?cmd=on'>Pump ON</a>";                        // кнопка ручного примусового запуску насоса
  html += "<a class='btn' href='/pump?cmd=off'>Pump OFF</a>";                           // кнопка ручної зупинки свердловинного насоса
  html += "<a class='btn' href='/pump?cmd=auto'>Auto Mode</a></div>";                   // кнопка повернення в автоматичний режим
  html += "<div class='spec'>" + String(currentAi.llmTaskSpec) + "</div>";              // вивід інженерного висновку штучного інтелекту
  html += "</div></body></html>";                                                       // закриття розмітки веб сторінки резервуара
  server.send(200, "text/html", html);                                                  // відправка сформованої веб панелі у браузер
}                                                                                       // завершення обробника головної веб сторінки

void handleWebPumpCmd() {                                                               // обробка команд керування насосом з веб панелі
  if (server.hasArg("cmd")) {                                                           // перевірка наявності параметра команди у запиті
    String cmd = server.arg("cmd");                                                     // зчитування значення переданої команди керування
    if (cmd == "on") {                                                                  // перевірка команди ручного увімкнення насоса
      manualPumpMode = true;                                                            // перехід у ручний режим керування насосом
      pumpRelayActive = true;                                                           // встановлення активного стану насоса
      digitalWrite(PIN_RELAY_PUMP, HIGH);                                               // подача сигналу ввімкнення на реле насоса
      logEvent("WEB_CTRL", "Manual override: Borehole pump switched ON");               // запис у журнал про ручний запуск насоса
    } else if (cmd == "off") {                                                          // перевірка команди ручного вимкнення насоса
      manualPumpMode = true;                                                            // перехід у ручний режим блокування насоса
      pumpRelayActive = false;                                                          // встановлення вимкненого стану насоса
      digitalWrite(PIN_RELAY_PUMP, LOW);                                                // зняття керуючого сигналу з реле насоса
      logEvent("WEB_CTRL", "Manual override: Borehole pump switched OFF");              // запис у журнал про ручну зупинку насоса
    } else {                                                                            // гілка повернення до автоматичного керування
      manualPumpMode = false;                                                           // вимкнення ручного перевизначення режиму
      logEvent("WEB_CTRL", "Switched back to automatic level control");                 // запис у журнал про активацію авторежиму
    }                                                                                   // завершення розбору команди веб інтерфейсу
  }                                                                                     // завершення перевірки аргументу запиту
  server.sendHeader("Location", "/");                                                   // встановлення заголовка перенаправлення на головну
  server.send(303);                                                                     // відправка коду перенаправлення клієнту браузера
}                                                                                       // завершення обробника команд керування насосом

void handleWebJson() {                                                                  // формування пакету телеметрії бака у форматі json
  char json[240];                                                                       // буфер для збереження текстового пакета телеметрії
  const char* fmt = "{\"lvl\":%.1f,\"vol\":%.0f,\"drp\":%.2f,\"pmp\":%d,\"lk\":%d}";    // шаблон полів рівня об єму спаду та статусів
  snprintf(json, sizeof(json), fmt, currentAi.levelPercent, currentAi.volumeLiters,     // запис рівня та літражу води у текстовий буфер
           currentAi.dropRatePctPerMin, pumpRelayActive ? 1 : 0,                        // підстановка швидкості спаду та стану реле насоса
           currentAi.leakDetected ? 1 : 0);                                             // підстановка прапорця виявленого нічного витоку
  server.send(200, "application/json", json);                                           // відправка сформованого json пакета клієнту
}                                                                                       // завершення обробника json телеметрії резервуара

void printDataTable() {                                                                 // вивід періодичної таблиці телеметрії у консоль
  Serial.println();                                                                     // порожній рядок для відділення блоку таблиці
  Serial.println("Reservoir Telemetry and Leak Analysis Table:");                       // заголовок діагностичної таблиці резервуара води
  Serial.print("Filtered Radar Distance: ");                                            // вивід мітки згладженої дистанції далекоміра
  Serial.print(currentAi.filteredDistCm, 1);                                            // вивід відстані до поверхні води у сантиметрах
  Serial.println(" cm");                                                                // вивід одиниці вимірювання сантиметри
  Serial.print("Water Level / Volume: ");                                               // вивід мітки рівня та об єму води у баку
  Serial.print(currentAi.levelPercent, 1);                                              // вивід відсотка заповнення водонапірного бака
  Serial.print(" % / ");                                                                // вивід роздільника відсотків та літражу
  Serial.print(currentAi.volumeLiters, 0);                                              // вивід поточного запасу води у літрах
  Serial.println(" L");                                                                 // вивід одиниці вимірювання літри
  Serial.print("Night Level Drop Rate: ");                                              // вивід мітки швидкості падіння рівня вночі
  Serial.print(currentAi.dropRatePctPerMin, 2);                                         // вивід швидкості спаду у відсотках за хвилину
  Serial.print(" %/min | Est Leak: ");                                                  // вивід роздільника оцінки втрат через протікання
  Serial.print(currentAi.estLeakLitersPerHour, 1);                                      // вивід прогнозованого витоку у літрах за годину
  Serial.println(" L/h");                                                               // вивід одиниці вимірювання літри за годину
  Serial.print("Borehole Pump Relay: ");                                                // вивід мітки стану силового реле насоса
  Serial.print(pumpRelayActive ? "ON" : "OFF");                                         // вивід поточного стану свердловинного насоса
  Serial.print(" | Mode: ");                                                            // вивід роздільника режиму керування
  Serial.print(manualPumpMode ? "MANUAL" : "AUTO");                                     // вивід активного режиму керування насосом
  Serial.print(" | Warning LED: ");                                                     // вивід роздільника стану аварійного світлодіода
  Serial.println(alertLedState ? "ON" : "OFF");                                         // вивід стану світлодіода граничного рівня
  Serial.print("AI Diagnostic State: ");                                                // вивід мітки класифікованого стану резервуара
  Serial.println(aiTank.getStateTitle(currentAi.state));                                // вивід текстової назви стану безпеки бака
  Serial.println(currentAi.llmTaskSpec);                                                // вивід інженерної рекомендації штучного інтелекту
  Serial.println();                                                                     // завершальний порожній рядок після таблиці
}                                                                                       // завершення функції виводу таблиці телеметрії

void setup() {                                                                          // початкове налаштування апаратних вузлів контролера
  Serial.begin(115200);                                                                 // ініціалізація послідовного порту для моніторингу
  delay(250);                                                                           // коротка пауза стабілізації живлення після старту
  Serial.println();                                                                     // порожній рядок перед стартовим банером
  Serial.println("===================");                                                // верхня рамка стартового інформаційного банера
  Serial.println("Intelligent Water Reservoir and Leak Monitor");                       // назва проєкту резервуара води англійською мовою
  Serial.println("===================");                                                // нижня рамка стартового інформаційного банера
  Serial.println();                                                                     // відступ порожнім рядком після заголовка

  pinMode(PIN_TRIG, OUTPUT);                                                            // налаштування виводу запуску радара на вихід
  pinMode(PIN_ECHO, INPUT);                                                             // налаштування виводу прийому луни радара на вхід
  pinMode(PIN_RELAY_PUMP, OUTPUT);                                                      // налаштування лінії керування реле насоса на вихід
  pinMode(PIN_LED_ALERT, OUTPUT);                                                       // налаштування лінії аварійного світлодіода на вихід
  digitalWrite(PIN_TRIG, LOW);                                                          // встановлення низького рівня на лінії запуску радара
  digitalWrite(PIN_RELAY_PUMP, LOW);                                                    // початкове вимкнення реле свердловинного насоса
  digitalWrite(PIN_LED_ALERT, LOW);                                                     // початкове вимкнення світлодіода попередження

  aiTank.init();                                                                        // ініціалізація моделі виявлення протікань резервуара
  float startDist = readUltrasonicCm();                                                 // первинне вимірювання дистанції до дзеркала води
  currentAi = aiTank.evaluate(startDist, pumpRelayActive);                              // первинний розрахунок об єму води та стану бака
  prevTankState = currentAi.state;                                                      // фіксація початкового класифікованого стану
  logEvent("SYSTEM", "Ultrasonic radar pump relay and warning LED initialized");        // запис у журнал про готовність периферії

  WiFi.begin(WIFI_SSID, WIFI_PASS);                                                     // запуск підключення до бездротової мережі
  Serial.print("Connecting to WiFi");                                                   // вивід повідомлення про пошук точки доступу
  unsigned long wifiStart = millis();                                                   // фіксація моменту початку підключення до мережі
  while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 5000) {                // очікування з єднання з лімітом п ять секунд
    delay(200);                                                                         // пауза між перевірками статусу бездротової мережі
    Serial.print(".");                                                                  // друк індикатора прогресу підключення у консоль
  }                                                                                     // завершення циклу очікування бездротової мережі
  Serial.println();                                                                     // перехід на новий рядок після завершення підключення

  server.on("/", handleWebDashboard);                                                   // реєстрація маршруту графічної веб панелі бака
  server.on("/pump", handleWebPumpCmd);                                                 // реєстрація маршруту команд керування насосом
  server.on("/json", handleWebJson);                                                    // реєстрація маршруту отримання json телеметрії
  server.begin();                                                                       // запуск локального веб сервера моніторингу бака
  if (WiFi.status() == WL_CONNECTED) {                                                  // перевірка успішного отримання мережевої адреси
    logEvent("NETWORK", "WiFi connected and reservoir Web server started");             // підтвердження запуску мережі та веб сервера
    Serial.print("IP Address: ");                                                       // вивід заголовка отриманої мережевої адреси
    Serial.println(WiFi.localIP());                                                     // вивід локальної адреси мікроконтролера
    Serial.print("Web Reservoir Panel URL: http://");                                   // вивід префікса посилання на веб панель бака
    Serial.print(WiFi.localIP());                                                       // вивід адреси веб інтерфейсу резервуара
    Serial.println("/");                                                                // завершення рядка посилання на веб інтерфейс
  } else {                                                                              // гілка автономної роботи без бездротової мережі
    logEvent("NETWORK", "WiFi offline running autonomous reservoir control");           // повідомлення про перехід в автономний режим
  }                                                                                     // завершення перевірки бездротового з єднання

  applyActuators();                                                                     // первинне узгодження стану реле та світлодіода
  logEvent("AI_TANK", currentAi.llmTaskSpec);                                           // вивід стартового висновку штучного інтелекту
  unsigned long bootDoneMs = millis();                                                  // фіксація моменту завершення ініціалізації
  lastSensorMs = bootDoneMs;                                                            // синхронізація таймера опитування далекоміра
  lastSerialTableMs = bootDoneMs;                                                       // синхронізація таймера першого виводу таблиці
}                                                                                       // завершення функції початкового налаштування

void loop() {                                                                           // головний безперервний цикл роботи контролера бака
  server.handleClient();                                                                // обслуговування запитів браузера до веб панелі

  if (millis() - lastSensorMs >= 500) {                                                 // періодичне опитування радара кожні пів секунди
    lastSensorMs = millis();                                                            // оновлення мітки часу зчитування далекоміра
    float rawDist = readUltrasonicCm();                                                 // вимірювання поточної відстані до поверхні води
    currentAi = aiTank.evaluate(rawDist, pumpRelayActive);                              // оновлення фільтра хвиль об єму та детектора витоку
    applyActuators();                                                                   // комутація реле свердловинного насоса та світлодіода
  }                                                                                     // завершення блоку опитування сенсора та моделі

  if (millis() - lastSerialTableMs >= 4000) {                                           // періодичний вивід таблиці кожні чотири секунди
    lastSerialTableMs = millis();                                                       // оновлення мітки часу термінального звіту
    printDataTable();                                                                   // вивід структурованої таблиці резервуара у консоль
  }                                                                                     // завершення блоку виводу діагностичної таблиці
}                                                                                       // завершення головного циклу програми