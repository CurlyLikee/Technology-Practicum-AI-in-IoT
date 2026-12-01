#include <Arduino.h>                                                                    // базова бібліотека функцій мікроконтролера
#include <WiFi.h>                                                                       // модуль бездротового мережевого підключення
#include <WebServer.h>                                                                  // локальний веб сервер вибору кольорів та сцен
#include <Adafruit_NeoPixel.h>                                                          // драйвер адресного світлодіодного кільця нічника
#include "driver/ledc.h"                                                                // апаратний генератор звукових частот музичної скриньки
#include "esp_log.h"                                                                    // модуль керування системними повідомленнями ядра
#include "ai_mood_light.h"                                                              // модуль штучного інтелекту підбору колірної температури

#define PIN_LDR 34                                                                      // аналоговий вхід фоторезистора рівня темряви
#define PIN_NEOPIXEL 15                                                                 // лінія передачі даних адресного кільця світлодіодів
#define NUM_PIXELS 16                                                                   // кількість адресних світлодіодів у кільці нічника
#define PIN_BUZZER 27                                                                   // лінія керування п єзоелектричним зумером мелодії
#define PIN_BTN_THEME 18                                                                // тактова кнопка ручної зміни візуальних тем

const char* WIFI_SSID = "Wokwi-GUEST";                                                  // назва бездротової точки доступу симулятора
const char* WIFI_PASS = "";                                                             // пароль підключення до бездротової мережі

Adafruit_NeoPixel ring(NUM_PIXELS, PIN_NEOPIXEL, NEO_GRB + NEO_KHZ800);                 // об єкт керування адресним кільцем на шістнадцять діодів
WebServer server(80);                                                                   // об єкт локального веб сервера на стандартному порту
MoodLightAiEngine aiMood;                                                               // екземпляр моделі штучного інтелекту нічника
MoodLightAiState currentAi;                                                             // структура поточних параметрів світла та мелодії

const int LULLABY_NOTES[8] = {262, 330, 392, 330, 294, 349, 392, 262};                  // масив частот заспокійливої колискової мелодії у герцах
int currentBuzzerFreq = 0;                                                              // поточна встановлена частота звукового зумера
int currentNoteIdx = 0;                                                                 // індекс поточної ноти музичної скриньки
bool musicBoxEnabled = true;                                                            // прапорець дозволу відтворення заспокійливої мелодії
uint8_t animWaveStep = 0;                                                               // лічильник фази плавної хвилі адресного кільця
MoodSceneType prevScene = SCENE_SUNSET_WARM;                                            // попередня активна сцена для фіксації переходів
unsigned long lastSensorMs = 0;                                                         // мітка часу опитування фоторезистора та кільця
unsigned long lastNoteMs = 0;                                                           // мітка часу перемикання ноти колискової мелодії
unsigned long buzzerMuteMs = 0;                                                         // мітка часу паузи між нотами музичної скриньки
unsigned long lastSerialTableMs = 0;                                                    // мітка часу виводу таблиці телеметрії у консоль

void setBuzzerTone(int freq) {                                                          // безпечне керування частотою зумера через таймер
  if (freq != currentBuzzerFreq) {                                                      // перевірка зміни заданої частоти звучання
    currentBuzzerFreq = freq;                                                           // збереження нової активної частоти ноти
    if (freq > 0) {                                                                     // перевірка умови увімкнення звукової ноти
      ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, freq);                           // встановлення частоти апаратного генератора
      ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 512);                          // встановлення половинного заповнення імпульсу
      ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);                            // застосування нового значення шпаруватості
    } else {                                                                            // гілка повного вимкнення звукового випромінювача
      ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0);                            // обнулення шпаруватості каналу зумера
      ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);                            // зупинка генерації імпульсів на виводі
    }                                                                                   // завершення умови керування шпаруватістю
  }                                                                                     // завершення перевірки зміни частоти
}                                                                                       // завершення функції керування зумером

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

void updateNeoPixelRing() {                                                             // оновлення адресних світлових ефектів на кільці
  animWaveStep++;                                                                       // зсув фази світлової хвилі для плавного дихання
  float scale = (float)currentAi.brightnessPct / 100.0f;                                // коефіцієнт масштабування загальної яскравості кільця
  for (int i = 0; i < NUM_PIXELS; i++) {                                                // цикл оновлення кожного з шістнадцяти діодів
    int wave = ((i * 16 + animWaveStep * 12) % 64) - 32;                                // обчислення локальної хвилі м якого переливу
    if (wave < 0) {                                                                     // симетричне відображення від ємної півхвилі
      wave = -wave;                                                                     // отримання додатного значення модуляції світла
    }                                                                                   // завершення обчислення амплітуди хвилі
    float mod = 0.72f + (float)wave * 0.009f;                                           // множник м якого дихання для поточного пікселя
    uint8_t r = (uint8_t)((float)currentAi.redVal * scale * mod);                       // розрахунок червоної компоненти поточного діода
    uint8_t g = (uint8_t)((float)currentAi.greenVal * scale * mod);                     // розрахунок зеленої компоненти поточного діода
    uint8_t b = (uint8_t)((float)currentAi.blueVal * scale * mod);                      // розрахунок синьої компоненти поточного діода
    ring.setPixelColor(i, ring.Color(r, g, b));                                         // запис обчисленого теплого кольору у буфер кільця
  }                                                                                     // завершення циклу заповнення адресного кільця
  ring.show();                                                                          // передача сформованого кадру на світлодіодне кільце
}                                                                                       // завершення функції оновлення адресного кільця

void updateLullabyMusic() {                                                             // неблокуюче відтворення нот заспокійливої мелодії
  unsigned long now = millis();                                                         // зчитування поточного системного часу мікроконтролера
  if (!currentAi.melodyActive) {                                                        // перевірка вимкнення мелодії у поточній сцені
    if (currentBuzzerFreq > 0) {                                                        // перевірка чи залишився зумер увімкненим
      setBuzzerTone(0);                                                                 // примусове вимкнення звуку зумера
    }                                                                                   // завершення перевірки активного зумера
    return;                                                                             // вихід за відсутності дозволу на програвання
  }                                                                                     // завершення перевірки дозволу музичної скриньки

  if (currentBuzzerFreq > 0 && now >= buzzerMuteMs) {                                   // перевірка завершення тривалості звучання ноти
    setBuzzerTone(0);                                                                   // коротка пауза тиші між сусідніми нотами
  }                                                                                     // завершення формування паузи між нотами

  if (now - lastNoteMs >= 750) {                                                        // перехід до наступної ноти кожні сімсот п ятдесят мс
    lastNoteMs = now;                                                                   // оновлення мітки часу старту чергової ноти
    int freq = LULLABY_NOTES[currentNoteIdx];                                           // вибір частоти поточної ноти з масиву колискової
    currentNoteIdx = (currentNoteIdx + 1) % 8;                                          // циклічний перехід до наступної ноти мелодії
    setBuzzerTone(freq);                                                                // запуск генерації частоти обраної музичної ноти
    buzzerMuteMs = now + 260;                                                           // встановлення тривалості м якого звучання ноти
  }                                                                                     // завершення блоку програвання чергової ноти
}                                                                                       // завершення функції музичної скриньки

void checkThemeButton() {                                                               // опитування тактової кнопки ручної зміни теми
  static unsigned long lastPressMs = 0;                                                 // мітка часу попереднього натискання кнопки
  if (millis() - lastPressMs < 300) {                                                   // фільтрація брязкоту контактів триста мілісекунд
    return;                                                                             // вихід до завершення інтервалу антибрязкоту
  }                                                                                     // завершення перевірки інтервалу стабілізації

  if (digitalRead(PIN_BTN_THEME) == LOW) {                                              // перевірка натискання кнопки зміни візуальної теми
    lastPressMs = millis();                                                             // фіксація моменту натискання тактової кнопки
    int mode = aiMood.cycleNextTheme();                                                 // перемикання на наступну візуальну сцену нічника
    int rawAdc = analogRead(PIN_LDR);                                                   // зчитування поточного стану фоторезистора
    currentAi = aiMood.evaluate(rawAdc, musicBoxEnabled);                               // миттєвий перерахунок палітри та привітання
    updateNeoPixelRing();                                                               // оновлення кольорів на адресному кільці
    setBuzzerTone(1760);                                                                // короткий мелодійний сигнал підтвердження кнопки
    buzzerMuteMs = millis() + 70;                                                       // тривалість звукового відгуку сімдесят мілісекунд
    char msg[72];                                                                       // буфер формування повідомлення про зміну теми
    if (mode == -1) {                                                                   // перевірка повернення у режим автопідбору
      snprintf(msg, sizeof(msg), "Button -> AUTO mode | Scene: %s",                     // шаблон повідомлення активації авторежиму
               aiMood.getSceneTitle(currentAi.activeScene));                            // підстановка назви автоматично обраної сцени
    } else {                                                                            // гілка фіксації ручної візуальної теми
      snprintf(msg, sizeof(msg), "Button -> MANUAL theme: %s",                          // шаблон повідомлення ручного вибору сцени
               aiMood.getSceneTitle(currentAi.activeScene));                            // підстановка назви обраної візуальної теми
    }                                                                                   // завершення формування тексту події кнопки
    logEvent("THEME_BTN", msg);                                                         // запис події перемикання теми у журнал
  }                                                                                     // завершення обробки натискання кнопки
}                                                                                       // завершення функції опитування кнопки теми

void handleWebRoot() {                                                                  // формування веб сторінки локального вибору кольорів
  String html = "<!DOCTYPE html><html><head><meta charset='utf-8'>";                    // початок документа веб панелі розумного нічника
  html += "<meta http-equiv='refresh' content='3'>";                                    // автоматичне оновлення сторінки кожні три секунди
  html += "<title>Smart Nightlight Gift</title>";                                       // заголовок вкладки браузера нічника подарунка
  html += "<style>body{font-family:Arial;background:#1a162b;color:#f5f0ff;";            // оформлення темного вечірнього фону веб панелі
  html += "text-align:center;}.card{background:#282240;max-width:460px;";               // стилізація центральної картки керування світлом
  html += "margin:20px auto;padding:20px;border-radius:14px;}";                         // відступи та закруглення кутів картки нічника
  html += ".greet{background:#39305c;padding:10px;border-radius:8px;}";                 // стиль блоку персоналізованого привітання моделі
  html += ".btn{display:inline-block;margin:5px;padding:8px 12px;color:#fff;";          // базовий стиль кнопок вибору кольорів та сцен
  html += "background:#6a4c93;border-radius:6px;text-decoration:none;}</style></head>"; // завершення таблиці стилів веб інтерфейсу
  html += "<body><div class='card'><h2>Adaptive Nightlight and Music Box</h2>";         // відкриття картки та вивід назви подарунка
  html += "<p>Darkness: <b>" + String(currentAi.darknessPercent, 1) + " %</b>";         // вивід поточного рівня темряви у кімнаті
  html += " | Dusk Rate: <b>" + String(currentAi.duskRatePctPerMin, 2);                 // вивід швидкості вечірнього згасання світла
  html += " %/min</b></p><p>AI Scene: <b>";                                             // підпис активної світлової сцени настрою
  html += String(aiMood.getSceneTitle(currentAi.activeScene));                          // вивід назви активної світлової сцени
  html += "</b> | Mode: <b>" + String(aiMood.isAutoMode() ? "AUTO" : "MANUAL");         // вивід поточного режиму підбору кольорів
  html += "</b></p><p>Color Temp: <b>" + String(currentAi.colorTempKelvin) + " K</b>";  // вивід колірної температури світіння у кельвінах
  html += " | Brightness: <b>" + String(currentAi.brightnessPct) + " %</b></p>";        // вивід плавної яскравості адресного кільця
  html += "<p>RGB Palette: <b>(" + String(currentAi.redVal) + ",";                      // вивід червоної складової поточної палітри
  html += String(currentAi.greenVal) + "," + String(currentAi.blueVal) + ")</b>";       // вивід зеленої та синьої складових кільця
  html += " | Lullaby: <b>" + String(currentAi.melodyActive ? "PLAYING" : "MUTE");      // вивід стану відтворення колискової мелодії
  html += "</b></p><div><a class='btn' href='/set?c=amber'>Warm Amber</a>";             // кнопка вибору теплого бурштинового кольору
  html += "<a class='btn' href='/set?c=rose'>Sunset Rose</a>";                          // кнопка вибору ніжного рожевого заходу
  html += "<a class='btn' href='/set?c=violet'>Dream Violet</a>";                       // кнопка вибору казкового фіолетового сяйва
  html += "<a class='btn' href='/set?c=auto'>AI Auto</a>";                              // кнопка повернення до автоматичного підбору
  html += "<a class='btn' href='/set?c=music'>Toggle Music</a></div>";                  // кнопка увімкнення або вимкнення мелодії
  html += "<div class='greet'>" + String(currentAi.llmGreeting) + "</div>";             // вивід персоналізованого привітання користувачу
  html += "</div></body></html>";                                                       // закриття розмітки веб сторінки нічника
  server.send(200, "text/html", html);                                                  // відправка веб сторінки клієнту браузера
}                                                                                       // завершення обробника головної веб панелі

void handleWebSet() {                                                                   // обробка вибору кольору та музики з браузера
  if (server.hasArg("c")) {                                                             // перевірка наявності параметра дії у запиті
    String c = server.arg("c");                                                         // зчитування обраного пресету з веб запиту
    if (c == "amber") {                                                                 // перевірка вибору бурштинової вечірньої палітри
      aiMood.setWebCustomColor(255, 130, 20);                                           // встановлення теплого бурштинового кольору кільця
      logEvent("WEB_COLOR", "Browser selected Warm Amber palette");                     // запис у журнал про вибір бурштинового тону
    } else if (c == "rose") {                                                           // перевірка вибору рожевої палітри заходу
      aiMood.setWebCustomColor(255, 85, 130);                                           // встановлення ніжного рожевого кольору кільця
      logEvent("WEB_COLOR", "Browser selected Sunset Rose palette");                    // запис у журнал про вибір рожевого тону
    } else if (c == "violet") {                                                         // перевірка вибору лавандово фіолетової палітри
      aiMood.setWebCustomColor(180, 90, 255);                                           // встановлення лавандового кольору адресного кільця
      logEvent("WEB_COLOR", "Browser selected Dream Violet palette");                   // запис у журнал про вибір фіолетового тону
    } else if (c == "music") {                                                          // перевірка команди перемикання музичної скриньки
      musicBoxEnabled = !musicBoxEnabled;                                               // інверсія дозволу програвання колискової мелодії
      const char* mLog = musicBoxEnabled ? "Lullaby music ON" : "Lullaby music OFF";    // вибір тексту повідомлення стану музичної скриньки
      logEvent("WEB_MUSIC", mLog);                                                      // запис у журнал про зміну стану музики
    } else {                                                                            // гілка повернення до автоматичного AI режиму
      aiMood.setAutoMode();                                                             // активація автоматичного підбору колірної температури
      logEvent("WEB_COLOR", "Browser restored AI automatic mood scenes");               // запис у журнал про повернення в авторежим
    }                                                                                   // завершення розбору команди веб панелі
    int rawAdc = analogRead(PIN_LDR);                                                   // зчитування поточного рівня освітленості
    currentAi = aiMood.evaluate(rawAdc, musicBoxEnabled);                               // оновлення параметрів світла та мелодії
    updateNeoPixelRing();                                                               // миттєве застосування кольору на кільці
  }                                                                                     // завершення перевірки аргументу веб запиту
  server.sendHeader("Location", "/");                                                   // встановлення заголовка повернення на головну
  server.send(303);                                                                     // відправка редіректу клієнту веб браузера
}                                                                                       // завершення обробника налаштувань веб панелі

void handleWebJson() {                                                                  // формування пакету телеметрії нічника у форматі json
  char json[220];                                                                       // буфер збереження текстового пакета телеметрії
  const char* fmt = "{\"drk\":%.1f,\"kel\":%d,\"brt\":%d,\"r\":%d,\"g\":%d,\"b\":%d}";  // шаблон полів темряви кельвінів яскравості та кольору
  snprintf(json, sizeof(json), fmt, currentAi.darknessPercent,                          // запис відсотка темряви у текстовий буфер
           currentAi.colorTempKelvin, currentAi.brightnessPct,                          // підстановка температури світла та яскравості
           currentAi.redVal, currentAi.greenVal, currentAi.blueVal);                    // підстановка трьох компонент кольору кільця
  server.send(200, "application/json", json);                                           // відправка сформованого json пакета у браузер
}                                                                                       // завершення обробника json телеметрії нічника

void printDataTable() {                                                                 // вивід періодичної таблиці стану нічника у консоль
  Serial.println();                                                                     // порожній рядок для відділення блоку таблиці
  Serial.println("Nightlight Mood and Color Telemetry Table:");                         // заголовок діагностичної таблиці розумного нічника
  Serial.print("Room Darkness Level: ");                                                // вивід мітки рівня темряви у кімнаті
  Serial.print(currentAi.darknessPercent, 1);                                           // вивід згладженого відсотка темряви
  Serial.print(" % | Dusk Rate: ");                                                     // вивід роздільника швидкості настання сутінків
  Serial.print(currentAi.duskRatePctPerMin, 2);                                         // вивід градієнта сутінків у відсотках за хвилину
  Serial.println(" %/min");                                                             // вивід одиниці швидкості настання сутінків
  Serial.print("AI Color Temperature: ");                                               // вивід мітки підібраної колірної температури
  Serial.print(currentAi.colorTempKelvin);                                              // вивід температури світіння у кельвінах
  Serial.print(" K | Ring Brightness: ");                                               // вивід роздільника яскравості адресного кільця
  Serial.print(currentAi.brightnessPct);                                                // вивід поточного рівня яскравості у відсотках
  Serial.println(" %");                                                                 // вивід символу відсотка яскравості кільця
  Serial.print("NeoPixel RGB Palette: R=");                                             // вивід мітки червоного каналу адресного кільця
  Serial.print(currentAi.redVal);                                                       // вивід значення червоного компонента палітри
  Serial.print(" G=");                                                                  // вивід мітки зеленого каналу адресного кільця
  Serial.print(currentAi.greenVal);                                                     // вивід значення зеленого компонента палітри
  Serial.print(" B=");                                                                  // вивід мітки синього каналу адресного кільця
  Serial.println(currentAi.blueVal);                                                    // вивід значення синього компонента палітри
  Serial.print("Active Mood Scene: ");                                                  // вивід мітки поточної візуальної сцени
  Serial.print(aiMood.getSceneTitle(currentAi.activeScene));                            // вивід назви активної світлової теми
  Serial.print(" | Mode: ");                                                            // вивід роздільника режиму керування
  Serial.print(aiMood.isAutoMode() ? "AUTO" : "MANUAL");                                // вивід активного режиму вибору палітри
  Serial.print(" | Lullaby: ");                                                         // вивід роздільника стану музичної скриньки
  Serial.println(currentAi.melodyActive ? "PLAYING" : "MUTE");                          // вивід статусу програвання колискової мелодії
  Serial.println(currentAi.llmGreeting);                                                // вивід персоналізованого привітання від моделі
  Serial.println();                                                                     // завершальний порожній рядок після таблиці
}                                                                                       // завершення функції виводу таблиці телеметрії

void setup() {                                                                          // початкове налаштування апаратних вузлів нічника
  Serial.begin(115200);                                                                 // ініціалізація послідовного порту для моніторингу
  delay(250);                                                                           // коротка пауза стабілізації живлення після старту
  Serial.println();                                                                     // порожній рядок перед стартовим банером
  Serial.println("===================");                                                // верхня рамка стартового інформаційного банера
  Serial.println("Adaptive Ambient Nightlight and Lullaby Companion");                  // назва проєкту розумного нічника англійською мовою
  Serial.println("===================");                                                // нижня рамка стартового інформаційного банера
  Serial.println();                                                                     // відступ порожнім рядком після заголовка

  esp_log_level_set("*", ESP_LOG_NONE);                                                 // вимкнення системних налагоджувальних повідомлень
  esp_log_level_set("ledc", ESP_LOG_NONE);                                              // блокування попереджень драйвера звукового таймера

  ledc_timer_config_t ledc_timer = {                                                    // конфігурація апаратного таймера музичної скриньки
    .speed_mode = LEDC_LOW_SPEED_MODE,                                                  // вибір низькошвидкісного режиму роботи таймера
    .duty_resolution = LEDC_TIMER_10_BIT,                                               // встановлення розрядності шпаруватості десять біт
    .timer_num = LEDC_TIMER_0,                                                          // призначення нульового апаратного таймера
    .freq_hz = 2000,                                                                    // початкова базова частота дві тисячі герц
    .clk_cfg = LEDC_AUTO_CLK                                                            // автоматичний вибір джерела тактування
  };                                                                                    // завершення структури параметрів таймера
  ledc_timer_config(&ledc_timer);                                                       // застосування налаштувань таймера генератора

  ledc_channel_config_t ledc_channel = {                                                // конфігурація каналу керування п єзодинаміком
    .gpio_num = PIN_BUZZER,                                                             // прив язка виводу звукового випромінювача мелодії
    .speed_mode = LEDC_LOW_SPEED_MODE,                                                  // узгодження режиму швидкості з таймером
    .channel = LEDC_CHANNEL_0,                                                          // вибір нульового каналу модуляції
    .intr_type = LEDC_INTR_DISABLE,                                                     // вимкнення переривань генератора імпульсів
    .timer_sel = LEDC_TIMER_0,                                                          // підключення каналу до нульового таймера
    .duty = 0,                                                                          // початковий вимкнений стан без звуку
    .hpoint = 0                                                                         // нульовий зсув фази вихідного сигналу
  };                                                                                    // завершення структури конфігурації каналу
  ledc_channel_config(&ledc_channel);                                                   // ініціалізація апаратного каналу зумера

  pinMode(PIN_LDR, INPUT);                                                              // налаштування аналогового входу фоторезистора
  pinMode(PIN_BTN_THEME, INPUT_PULLUP);                                                 // увімкнення внутрішньої підтяжки кнопки зміни теми
  ring.begin();                                                                         // ініціалізація драйвера адресного кільця світлодіодів
  ring.clear();                                                                         // очищення буфера пікселів адресного кільця
  ring.show();                                                                          // фіксація початкового стану світлодіодного кільця

  aiMood.init();                                                                        // початкова ініціалізація моделі світлових сцен
  int startAdc = analogRead(PIN_LDR);                                                   // первинне зчитування рівня темряви з фоторезистора
  currentAi = aiMood.evaluate(startAdc, musicBoxEnabled);                               // первинний розрахунок колірної температури та сцени
  prevScene = currentAi.activeScene;                                                    // фіксація стартової активної візуальної сцени
  updateNeoPixelRing();                                                                 // встановлення початкового теплого світіння кільця
  logEvent("SYSTEM", "NeoPixel ring LDR sensor button and buzzer initialized");         // запис у журнал про готовність периферії

  WiFi.begin(WIFI_SSID, WIFI_PASS);                                                     // запуск підключення до бездротової мережі
  Serial.print("Connecting to WiFi");                                                   // вивід повідомлення про пошук точки доступу
  unsigned long wifiStart = millis();                                                   // фіксація моменту початку підключення до мережі
  while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 5000) {                // очікування з єднання з лімітом п ять секунд
    delay(200);                                                                         // пауза між перевірками статусу бездротової мережі
    Serial.print(".");                                                                  // друк індикатора прогресу підключення у консоль
  }                                                                                     // завершення циклу очікування бездротової мережі
  Serial.println();                                                                     // перехід на новий рядок після завершення підключення

  server.on("/", handleWebRoot);                                                        // реєстрація маршруту головної веб панелі нічника
  server.on("/set", handleWebSet);                                                      // реєстрація маршруту вибору кольору та музики
  server.on("/json", handleWebJson);                                                    // реєстрація маршруту отримання json телеметрії
  server.begin();                                                                       // запуск локального веб сервера вибору кольорів
  if (WiFi.status() == WL_CONNECTED) {                                                  // перевірка успішного отримання мережевої адреси
    logEvent("NETWORK", "WiFi connected and nightlight Web server started");            // підтвердження запуску мережі та веб сервера
    Serial.print("IP Address: ");                                                       // вивід заголовка отриманої мережевої адреси
    Serial.println(WiFi.localIP());                                                     // вивід локальної адреси мікроконтролера
    Serial.print("Web Nightlight Panel URL: http://");                                  // вивід префікса посилання на веб панель нічника
    Serial.print(WiFi.localIP());                                                       // вивід адреси веб інтерфейсу розумного нічника
    Serial.println("/");                                                                // завершення рядка посилання на веб інтерфейс
  } else {                                                                              // гілка автономної роботи без бездротової мережі
    logEvent("NETWORK", "WiFi offline running autonomous nightlight mode");             // повідомлення про перехід в автономний режим
  }                                                                                     // завершення перевірки бездротового з єднання

  logEvent("AI_MOOD", currentAi.llmGreeting);                                           // вивід стартового персоналізованого привітання
  unsigned long bootDoneMs = millis();                                                  // фіксація моменту завершення стартової ініціалізації
  lastSensorMs = bootDoneMs;                                                            // синхронізація таймера опитування фоторезистора
  lastNoteMs = bootDoneMs;                                                              // синхронізація таймера програвання музичних нот
  lastSerialTableMs = bootDoneMs;                                                       // синхронізація таймера першого виводу таблиці
}                                                                                       // завершення функції початкового налаштування

void loop() {                                                                           // головний безперервний цикл роботи розумного нічника
  server.handleClient();                                                                // обслуговування запитів браузера до веб панелі
  checkThemeButton();                                                                   // опитування тактової кнопки зміни візуальних тем
  updateLullabyMusic();                                                                 // відтворення частот музичних нот колискової мелодії

  if (millis() - lastSensorMs >= 300) {                                                 // періодичне оновлення світла кожні триста мілісекунд
    lastSensorMs = millis();                                                            // оновлення мітки часу опитування фоторезистора
    int rawAdc = analogRead(PIN_LDR);                                                   // зчитування поточного рівня темряви з датчика
    currentAi = aiMood.evaluate(rawAdc, musicBoxEnabled);                               // перерахунок колірної температури та сцени настрою
    updateNeoPixelRing();                                                               // плавне оновлення адресних світлових ефектів
    if (currentAi.activeScene != prevScene) {                                           // перевірка зміни класифікованої візуальної сцени
      prevScene = currentAi.activeScene;                                                // збереження нової активної сцени настрою
      logEvent("AI_MOOD", currentAi.llmGreeting);                                       // вивід нового персоналізованого привітання у журнал
    }                                                                                   // завершення перевірки зміни світлової сцени
  }                                                                                     // завершення блоку оновлення датчика та кільця

  if (millis() - lastSerialTableMs >= 4000) {                                           // періодичний вивід таблиці кожні чотири секунди
    lastSerialTableMs = millis();                                                       // оновлення мітки часу термінального звіту
    printDataTable();                                                                   // вивід структурованої таблиці нічника у консоль
  }                                                                                     // завершення блоку виводу діагностичної таблиці
}                                                                                       // завершення головного циклу програми