#include <Arduino.h>                                                                    // базова бібліотека функцій мікроконтролера
#include <WiFi.h>                                                                       // модуль бездротового мережевого підключення
#include <HTTPClient.h>                                                                 // клієнт передачі телеметрії у хмару ThingSpeak
#include "driver/ledc.h"                                                                // апаратний генератор звукових сигналів зумера
#include "esp_log.h"                                                                    // модуль керування системними повідомленнями ядра
#include "ai_obstacle_classifier.h"                                                     // модуль штучного інтелекту класифікації перешкод

#define PIN_TRIG 5                                                                      // лінія запуску імпульсу ультразвукового радара
#define PIN_ECHO 18                                                                     // лінія прийому відбитого сигналу далекоміра
#define PIN_LDR 34                                                                      // аналоговий вхід фоторезистора рівня сутінків
#define PIN_LED_LIGHT 23                                                                // білий світлодіод безпеки пішохода у темряві
#define PIN_BUZZER 25                                                                   // лінія керування п єзоелектричним зумером тривоги
#define PIN_BTN_SOS 19                                                                  // тактова кнопка екстреного виклику допомоги

const char* WIFI_SSID = "Wokwi-GUEST";                                                  // назва бездротової точки доступу симулятора
const char* WIFI_PASS = "";                                                             // пароль підключення до бездротової мережі
const char* TS_API_KEY = "5FZCYBL5A51UMR5H";                                            // ключ запису даних у хмарний канал ThingSpeak

CaneObstacleAi aiCane;                                                                  // екземпляр моделі класифікатора перешкод тростини
CaneAiAssessment currentAi;                                                             // структура поточних результатів аналізу обстановки

bool sosActive = false;                                                                 // поточний стан режиму екстреного виклику допомоги
bool lightState = false;                                                                // поточний стан білого ходового світлодіода
int currentBuzzerFreq = 0;                                                              // поточна встановлена частота звукового зумера
bool buzzerPulseOn = false;                                                             // поточний стан імпульсу звукового сповіщення
ObstacleClass prevObsClass = OBS_CLEAR;                                                 // попередній клас перешкоди для фіксації змін
unsigned long lastScanMs = 0;                                                           // мітка часу сканування радара кожні сто мілісекунд
unsigned long lastBeepToggleMs = 0;                                                     // мітка часу перемикання імпульсу звукового зумера
unsigned long lastSerialTableMs = 0;                                                    // мітка часу виводу таблиці телеметрії у консоль
unsigned long lastCloudSendMs = 0;                                                      // мітка часу відправки даних у хмару ThingSpeak

void setBuzzerTone(int freq) {                                                          // безпечне керування частотою зумера через таймер
  if (freq != currentBuzzerFreq) {                                                      // перевірка зміни заданої частоти звучання
    currentBuzzerFreq = freq;                                                           // збереження нової активної частоти сповіщення
    if (freq > 0) {                                                                     // перевірка умови увімкнення звукового сигналу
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

float readUltrasonicCm() {                                                              // сканування відстані до перешкоди радаром
  digitalWrite(PIN_TRIG, LOW);                                                          // скидання лінії запуску ультразвукового імпульсу
  delayMicroseconds(2);                                                                 // коротка пауза стабілізації перед випромінюванням
  digitalWrite(PIN_TRIG, HIGH);                                                         // подача керуючого імпульсу на випромінювач радара
  delayMicroseconds(10);                                                                // утримання високого рівня десять мікросекунд
  digitalWrite(PIN_TRIG, LOW);                                                          // завершення генерації зондуючого імпульсу
  long duration = pulseIn(PIN_ECHO, HIGH, 25000);                                       // вимірювання тривалості луни з захисним таймаутом
  if (duration <= 0) {                                                                  // перевірка відсутності відбитого сигналу радара
    return 400.0f;                                                                      // повернення максимальної безпечної дистанції
  }                                                                                     // завершення перевірки коректності луни
  return (float)duration * 0.0343f * 0.5f;                                              // перерахунок часу проходження хвилі у сантиметри
}                                                                                       // завершення функції опитування ультразвукового сенсора

void updateBuzzerPulse() {                                                              // неблокуюче керування імпульсами зумера
  if (currentAi.beepIntervalMs <= 0) {                                                  // перевірка відсутності потреби звукового сигналу
    buzzerPulseOn = false;                                                              // скидання стану активного звукового імпульсу
    setBuzzerTone(0);                                                                   // повне вимкнення зумера на вільному маршруті
    return;                                                                             // вихід за відсутності перешкод поблизу
  }                                                                                     // завершення перевірки режиму тиші

  unsigned long now = millis();                                                         // зчитування поточного системного часу контролера
  if (now - lastBeepToggleMs >= (unsigned long)currentAi.beepIntervalMs) {              // перевірка настання моменту перемикання тону
    lastBeepToggleMs = now;                                                             // оновлення мітки часу імпульсу звукового сигналу
    buzzerPulseOn = !buzzerPulseOn;                                                     // інверсія стану звукового імпульсу попередження
    setBuzzerTone(buzzerPulseOn ? currentAi.beepFreqHz : 0);                            // подача заданої частоти або короткої паузи
  }                                                                                     // завершення циклу модуляції звукових імпульсів
}                                                                                       // завершення функції керування звуковим сповіщенням

void checkSosButton() {                                                                 // опитування тактової кнопки екстреного виклику
  static unsigned long lastPressMs = 0;                                                 // мітка часу попереднього натискання кнопки
  if (millis() - lastPressMs < 300) {                                                   // фільтрація брязкоту контактів триста мілісекунд
    return;                                                                             // вихід до завершення інтервалу стабілізації
  }                                                                                     // завершення перевірки інтервалу антибрязкоту

  if (digitalRead(PIN_BTN_SOS) == LOW) {                                                // перевірка натискання кнопки виклику допомоги
    lastPressMs = millis();                                                             // фіксація моменту натискання тривожної кнопки
    sosActive = !sosActive;                                                             // перемикання активності аварійного виклику допомоги
    if (sosActive) {                                                                    // перевірка переходу в режим екстреного виклику
      logEvent("SOS_ALERT", "Emergency SOS activated by pedestrian");                   // запис у журнал про активацію тривожної кнопки
    } else {                                                                            // гілка скасування екстреного виклику користувачем
      logEvent("SOS_ALERT", "Emergency SOS deactivated by pedestrian");                 // запис у журнал про скасування тривоги
    }                                                                                   // завершення логування стану тривожної кнопки
  }                                                                                     // завершення обробки натискання кнопки допомоги
}                                                                                       // завершення функції опитування тривожної кнопки

void sendToThingSpeak() {                                                               // відправка дистанції та тривоги у хмару ThingSpeak
  if (WiFi.status() != WL_CONNECTED) {                                                  // перевірка наявності бездротового підключення
    logEvent("CLOUD", "ThingSpeak skipped: WiFi offline");                              // повідомлення про пропуск відправки без мережі
    return;                                                                             // вихід за відсутності мережевого з єднання
  }                                                                                     // завершення перевірки статусу бездротової мережі

  HTTPClient http;                                                                      // створення об єкта клієнта мережевого запиту
  String url = "http://api.thingspeak.com/update?api_key=";                             // початок формування адреси хмарного каналу
  url += TS_API_KEY;                                                                    // додавання ключа запису каналу ThingSpeak
  url += "&field1=" + String(currentAi.filteredDistCm, 1);                              // передача згладженої відстані у перше поле
  url += "&field2=" + String(currentAi.closingSpeedCms, 1);                             // передача швидкості зближення у друге поле
  url += "&field3=" + String((int)currentAi.obsClass);                                  // передача класу перешкоди у третє поле
  url += "&field4=" + String(currentAi.darknessPct, 1);                                 // передача рівня сутінків у четверте поле
  url += "&field5=" + String(sosActive ? 1 : 0);                                        // передача статусу тривоги допомоги у п яте поле
  http.begin(url);                                                                      // ініціалізація запиту до сервера ThingSpeak
  int code = http.GET();                                                                // виконання мережевого запиту передачі телеметрії
  http.end();                                                                           // закриття з єднання після отримання відповіді
  if (code == 200) {                                                                    // перевірка успішного прийняття пакета сервером
    logEvent("CLOUD", "ThingSpeak obstacle and SOS telemetry sent");                    // підтвердження успішної передачі у хмарний канал
  } else {                                                                              // гілка обробки помилки відповіді хмарного сервера
    logEvent("CLOUD", "ThingSpeak upload returned non-200 code");                       // повідомлення про збій передачі у хмарний сервіс
  }                                                                                     // завершення перевірки коду відповіді сервера
}                                                                                       // завершення функції хмарної передачі телеметрії

void printDataTable() {                                                                 // вивід періодичної таблиці телеметрії у консоль
  Serial.println();                                                                     // порожній рядок для відділення блоку таблиці
  Serial.println("Assistive Cane Obstacle and Safety Table:");                          // заголовок діагностичної таблиці електронної тростини
  Serial.print("Filtered Obstacle Distance: ");                                         // вивід мітки згладженої дистанції до перешкоди
  Serial.print(currentAi.filteredDistCm, 1);                                            // вивід відстані до перешкоди у сантиметрах
  Serial.print(" cm | Closing Speed: ");                                                // вивід роздільника швидкості зближення
  Serial.print(currentAi.closingSpeedCms, 1);                                           // вивід швидкості скорочення дистанції
  Serial.println(" cm/s");                                                              // вивід одиниці швидкості сантиметри за секунду
  Serial.print("AI Obstacle Class: ");                                                  // вивід мітки класифікованого типу перешкоди
  Serial.print(aiCane.getClassTitle(currentAi.obsClass));                               // вивід текстової назви класу перешкоди
  Serial.print(" | Beep Pace: ");                                                       // вивід роздільника інтервалу звукового імпульсу
  Serial.print(currentAi.beepIntervalMs);                                               // вивід інтервалу пікання у мілісекундах
  Serial.println(" ms");                                                                // вивід одиниці вимірювання мілісекунди
  Serial.print("Twilight Darkness: ");                                                  // вивід мітки рівня вечірньої темряви
  Serial.print(currentAi.darknessPct, 1);                                               // вивід відсотка темряви у навколишньому середовищі
  Serial.print(" % | Safety Light: ");                                                  // вивід роздільника статусу ходового ліхтарика
  Serial.print(lightState ? "ON" : "OFF");                                              // вивід стану білого світлодіода безпеки
  Serial.print(" | SOS Alert: ");                                                       // вивід роздільника статусу кнопки допомоги
  Serial.println(sosActive ? "ACTIVE" : "STANDBY");                                     // вивід активного або чергового режиму тривоги
  Serial.println(currentAi.llmGuide);                                                   // вивід короткої інструкції штучного інтелекту
  Serial.println();                                                                     // завершальний порожній рядок після таблиці
}                                                                                       // завершення функції виводу таблиці телеметрії

void setup() {                                                                          // початкове налаштування апаратних вузлів тростини
  Serial.begin(115200);                                                                 // ініціалізація послідовного порту для моніторингу
  delay(250);                                                                           // коротка пауза стабілізації живлення після старту
  Serial.println();                                                                     // порожній рядок перед стартовим банером
  Serial.println("===================");                                                // верхня рамка стартового інформаційного банера
  Serial.println("Smart Assistive Navigation and Safety Cane");                         // назва проєкту електронної тростини англійською
  Serial.println("===================");                                                // нижня рамка стартового інформаційного банера
  Serial.println();                                                                     // відступ порожнім рядком після заголовка

  esp_log_level_set("*", ESP_LOG_NONE);                                                 // вимкнення системних налагоджувальних повідомлень
  esp_log_level_set("ledc", ESP_LOG_NONE);                                              // блокування попереджень драйвера звукового таймера

  ledc_timer_config_t ledc_timer = {                                                    // конфігурація апаратного таймера звукового каналу
    .speed_mode = LEDC_LOW_SPEED_MODE,                                                  // вибір низькошвидкісного режиму роботи таймера
    .duty_resolution = LEDC_TIMER_10_BIT,                                               // встановлення розрядності шпаруватості десять біт
    .timer_num = LEDC_TIMER_0,                                                          // призначення нульового апаратного таймера
    .freq_hz = 2000,                                                                    // початкова базова частота дві тисячі герц
    .clk_cfg = LEDC_AUTO_CLK                                                            // автоматичний вибір джерела тактування
  };                                                                                    // завершення структури параметрів таймера
  ledc_timer_config(&ledc_timer);                                                       // застосування налаштувань таймера генератора

  ledc_channel_config_t ledc_channel = {                                                // конфігурація каналу керування п єзодинаміком
    .gpio_num = PIN_BUZZER,                                                             // прив язка виводу звукового випромінювача тростини
    .speed_mode = LEDC_LOW_SPEED_MODE,                                                  // узгодження режиму швидкості з таймером
    .channel = LEDC_CHANNEL_0,                                                          // вибір нульового каналу модуляції
    .intr_type = LEDC_INTR_DISABLE,                                                     // вимкнення переривань генератора імпульсів
    .timer_sel = LEDC_TIMER_0,                                                          // підключення каналу до нульового таймера
    .duty = 0,                                                                          // початковий вимкнений стан без звуку
    .hpoint = 0                                                                         // нульовий зсув фази вихідного сигналу
  };                                                                                    // завершення структури конфігурації каналу
  ledc_channel_config(&ledc_channel);                                                   // ініціалізація апаратного каналу зумера

  pinMode(PIN_TRIG, OUTPUT);                                                            // налаштування виводу запуску радара на вихід
  pinMode(PIN_ECHO, INPUT);                                                             // налаштування виводу прийому луни на вхід
  pinMode(PIN_LDR, INPUT);                                                              // налаштування аналогового входу фоторезистора
  pinMode(PIN_LED_LIGHT, OUTPUT);                                                       // налаштування виводу білого ходового світлодіода
  pinMode(PIN_BTN_SOS, INPUT_PULLUP);                                                   // увімкнення внутрішньої підтяжки кнопки допомоги
  digitalWrite(PIN_TRIG, LOW);                                                          // встановлення низького рівня лінії запуску радара
  digitalWrite(PIN_LED_LIGHT, LOW);                                                     // початкове вимкнення ходового ліхтарика безпеки

  aiCane.init();                                                                        // ініціалізація моделі класифікатора перешкод
  float startDist = readUltrasonicCm();                                                 // первинне вимірювання дистанції ультразвуком
  int startLdr = analogRead(PIN_LDR);                                                   // первинне зчитування рівня сутінків
  currentAi = aiCane.evaluate(startDist, startLdr, sosActive);                          // первинний розрахунок класу перешкоди та світла
  prevObsClass = currentAi.obsClass;                                                    // фіксація стартового класу обстановки
  lightState = currentAi.safetyLightOn;                                                 // синхронізація початкового стану ліхтарика
  digitalWrite(PIN_LED_LIGHT, lightState ? HIGH : LOW);                                 // застосування стартового стану білого світлодіода
  logEvent("SYSTEM", "Radar LDR buzzer white LED and SOS button initialized");          // запис у журнал про готовність периферії

  WiFi.begin(WIFI_SSID, WIFI_PASS);                                                     // запуск підключення до бездротової мережі
  Serial.print("Connecting to WiFi");                                                   // вивід повідомлення про пошук точки доступу
  unsigned long wifiStart = millis();                                                   // фіксація моменту початку підключення до мережі
  while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 5000) {                // очікування з єднання з лімітом п ять секунд
    delay(200);                                                                         // пауза між перевірками статусу бездротової мережі
    Serial.print(".");                                                                  // друк індикатора прогресу підключення у консоль
  }                                                                                     // завершення циклу очікування бездротової мережі
  Serial.println();                                                                     // перехід на новий рядок після завершення підключення

  if (WiFi.status() == WL_CONNECTED) {                                                  // перевірка успішного отримання мережевої адреси
    logEvent("NETWORK", "WiFi connected for ThingSpeak telemetry");                     // підтвердження готовності каналу передачі у хмару
    Serial.print("IP Address: ");                                                       // вивід заголовка отриманої мережевої адреси
    Serial.println(WiFi.localIP());                                                     // вивід локальної адреси мікроконтролера
  } else {                                                                              // гілка автономної роботи без бездротової мережі
    logEvent("NETWORK", "WiFi offline running local assistive alerts");                 // повідомлення про перехід у локальний режим
  }                                                                                     // завершення перевірки бездротового з єднання

  logEvent("AI_CANE", currentAi.llmGuide);                                              // вивід стартової інструкції штучного інтелекту
  unsigned long bootDoneMs = millis();                                                  // фіксація моменту завершення стартової ініціалізації
  lastScanMs = bootDoneMs;                                                              // синхронізація таймера сканування кожні сто мс
  lastBeepToggleMs = bootDoneMs;                                                        // синхронізація таймера звукового імпульсу
  lastSerialTableMs = bootDoneMs;                                                       // синхронізація таймера першого виводу таблиці
  lastCloudSendMs = bootDoneMs;                                                         // синхронізація таймера передачі у ThingSpeak
}                                                                                       // завершення функції початкового налаштування

void loop() {                                                                           // головний безперервний цикл електронної тростини
  checkSosButton();                                                                     // опитування тактової кнопки екстреного виклику
  updateBuzzerPulse();                                                                  // оновлення ритму звукових імпульсів на зумері

  if (millis() - lastScanMs >= 100) {                                                   // періодичне сканування кожні сто мілісекунд
    lastScanMs = millis();                                                              // оновлення мітки часу ультразвукового сканування
    float rawDist = readUltrasonicCm();                                                 // вимірювання поточної відстані до перешкоди
    int rawLdr = analogRead(PIN_LDR);                                                   // зчитування поточного рівня сутінків з датчика
    currentAi = aiCane.evaluate(rawDist, rawLdr, sosActive);                            // класифікація типу перешкоди та темпу зближення

    if (currentAi.safetyLightOn != lightState) {                                        // перевірка зміни стану білого світлодіода безпеки
      lightState = currentAi.safetyLightOn;                                             // оновлення прапорця стану ходового ліхтарика
      digitalWrite(PIN_LED_LIGHT, lightState ? HIGH : LOW);                             // перемикання живлення білого світлодіода
      logEvent("SAFETY_LED", lightState ? "Headlight ON" : "Headlight OFF");            // запис у журнал про зміну стану ліхтарика
    }                                                                                   // завершення керування ходовим світлодіодом безпеки

    if (currentAi.obsClass != prevObsClass) {                                           // перевірка зміни визначеного класу перешкоди
      prevObsClass = currentAi.obsClass;                                                // збереження нового класу дорожньої обстановки
      logEvent("AI_CANE", currentAi.llmGuide);                                          // вивід нової інструкції штучного інтелекту у журнал
    }                                                                                   // завершення перевірки зміни класу перешкоди
  }                                                                                     // завершення блоку сканування радара та моделі

  if (millis() - lastSerialTableMs >= 4000) {                                           // періодичний вивід таблиці кожні чотири секунди
    lastSerialTableMs = millis();                                                       // оновлення мітки часу термінального звіту
    printDataTable();                                                                   // вивід структурованої таблиці тростини у консоль
  }                                                                                     // завершення блоку виводу діагностичної таблиці

  if (millis() - lastCloudSendMs >= 15000) {                                            // періодична відправка у хмару кожні п ятнадцять с
    lastCloudSendMs = millis();                                                         // оновлення мітки часу хмарної телеметрії
    sendToThingSpeak();                                                                 // передача дистанції та статусу в ThingSpeak
  }                                                                                     // завершення блоку хмарної передачі даних
}                                                                                       // завершення головного циклу програми