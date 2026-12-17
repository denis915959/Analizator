/*#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include "Arduino.h"
#include "Wire.h"
#include <FS.h>
#include <SD.h>
#include <sd_defines.h>
#include <sd_diskio.h>
#include <SPI.h>
#include <ESP8266_LCD_1602_RUS.h>
#include <font_LCD_1602_RUS.h>
#include <Preferences.h>
#include <vector>

// Для ESP32 core версии 3.x и новее
#define PWM_PIN 13          // ВАЖНО: замените 39 на любой доступный выходной пин (32, 33, 25 и т.д.)
#define PWM_FREQ 5000       // Частота 5 кГц
#define PWM_RESOLUTION 12   // 12 бит разрешение (значения 0-4095)

class Termistor{ // термистор в радиаторе
  const int n=100;
  public:
  Termistor(){
    pinMode(36, INPUT); // термистор
  }

  int get_data_termo(){  
    int sum = 0;
    for(int i=0; i<n; i++){
      sum+=analogRead(36);
    }
    return((int)(sum/n));
  } 
};

class Transistor{
  private:
  static const int arr_size = 22;  // Размер массивов
  const int del_led_arr[arr_size] = {
      1470, 1540, 1680, 1749, 1840, 1940, 2060, 2240, 2290, 2380,
      2460, 2560, 2670, 2760, 2870, 2960, 3070, 3220, 3460, 3570,
      3610, 3700
  };
  const int gate_arr[arr_size] = {
      4000, 3800, 3600, 3400, 3200, 3000, 2800, 2600, 2400, 2200,
      2000, 1800, 1600, 1400, 1200, 1000, 800, 600, 400, 200,
      100, 10
  };
  public:
  int calculate_gate(int del_led) {
    // Проверка граничных условий
    if (del_led <= 1470) return 4000;
    if (del_led >= 3700) return 10;
    
    // Линейный поиск интервала
    for (int i = 0; i < arr_size - 1; i++) {
        int x1 = del_led_arr[i];
        int x2 = del_led_arr[i + 1];
        
        if (del_led >= x1 && del_led <= x2) {
            int y1 = gate_arr[i];
            int y2 = gate_arr[i + 1];
            
            int gate = y1 + (y2 - y1) * (del_led - x1) / (x2 - x1);
            return gate;
        }
    }
    return -1;
  }
};

// Глобальные переменные
int led_now_print = 0;
bool print_percents = false;
int percent_led = 0;

const int charge_pin_led_1 = 33;
const int charge_pin_led_2 = 34;
LCD_1602_RUS lcd(0x27, 20, 4);

void print_charge(int charge){
    lcd.setCursor(0, 0);
    lcd.print("    ");
    lcd.setCursor(0, 0);
    lcd.print(charge, DEC);
    lcd.print("%");
}

void print_led(int led){ // добавить второй аргумент - проценты выводить или мкМ
    led_now_print = led;
    lcd.setCursor(13, 0);
    lcd.print("     ");
    lcd.setCursor(13, 0);
    lcd.print(led, DEC);
    if(!print_percents){
      lcd.setCursor(17, 0);
      lcd.print("mkM");
    } else{
      if(led<10){
        lcd.setCursor(16, 0);
      } else if(led<100){
        lcd.setCursor(17, 0);
      } else{
        lcd.setCursor(18, 0);
      }
      lcd.print("% ");
      if(led<100){ // это надо, так как иначе будет АЖМИТЕ, а не НАЖМИТЕ
        lcd.print(" ");
      }
    }
  }

int get_delitel_led(){
  int num_iter_led = 10;
  int charge_sum_1 = 0;
  int charge_sum_2 = 0;
  for(int i=0; i<num_iter_led; i++){
    charge_sum_1+=analogRead(charge_pin_led_1);
    charge_sum_2+=analogRead(charge_pin_led_2);
  }
  int result_1 = (int)(charge_sum_1/num_iter_led);
  int result_2 = (int)(charge_sum_2/num_iter_led);
  int result = (int)((result_1 + result_2)/2);
  return(result);
}

// Фильтр нижних частот для измерений
class LowPassFilter {
private:
    float alpha;
    float filtered_value;
public:
    LowPassFilter(float alpha = 0.1) : alpha(alpha), filtered_value(0) {}
    
    float filter(float raw) {
        filtered_value = alpha * raw + (1 - alpha) * filtered_value;
        return filtered_value;
    }
    
    void reset(float value) {
        filtered_value = value;
    }
};

// Глобальные переменные для ПИД-регулятора
int target_brightness = 3000;
int current_gate = 1000;
int stable_counter = 0;
bool regulation_enabled = true;

// Параметры ПИД-регулятора
float Kp = 0.5;
float Ki = 0.05;
float Kd = 0.1;
float integral = 0;
float last_error = 0;

LowPassFilter led_filter(0.15);

// Функция ПИД-регулятора
int pid_control(int setpoint, int measured) {
    float error = setpoint - measured;
    
    float P = Kp * error;
    
    integral += error;
    integral = constrain(integral, -1000.0f, 1000.0f);
    float I = Ki * integral;
    
    float D = Kd * (error - last_error);
    last_error = error;
    
    int output = current_gate + (int)(P + I + D);
    
    output = constrain(output, 0, 4095);
    
    return output;
}

// Улучшенная функция получения данных с делителя
int get_stable_led_reading() {
    const int samples = 30;
    const int sample_delay_us = 100;
    
    long sum = 0;
    for(int i = 0; i < samples; i++) {
        sum += get_delitel_led();
        delayMicroseconds(sample_delay_us);
    }
    
    float raw_average = sum / (float)samples;
    float filtered = led_filter.filter(raw_average);
    
    return (int)filtered;
}

Transistor transistor;
Termistor termistor;

void regulate_brightness() {
    int current_led = get_stable_led_reading();
    
    static int last_stable_led = current_led;
    static int stable_samples = 0;
    
    int delta = abs(current_led - target_brightness);
    
    // Адаптивное изменение коэффициентов
    if(delta > 50) {
        Kp = 0.8; Ki = 0.1; Kd = 0.15;
    } else if(delta > 20) {
        Kp = 0.5; Ki = 0.05; Kd = 0.1;
    } else {
        Kp = 0.3; Ki = 0.02; Kd = 0.05;
    }
    
    int new_gate = pid_control(target_brightness, current_led);
    
    if(abs(current_led - last_stable_led) <= 2) {
        stable_samples++;
    } else {
        stable_samples = 0;
    }
    
    last_stable_led = current_led;
    
    if(abs(new_gate - current_gate) > 2 || stable_samples < 5) {
        current_gate = new_gate;
        ledcWrite(PWM_PIN, current_gate);
    }
    
    // Вывод отладочной информации
    //Serial.printf("Target: %d, Current: %d, Gate: %d, Delta: %d\n", 
    //              target_brightness, current_led, current_gate, delta);
    
    print_led(current_led);
    lcd.setCursor(0, 2);
    lcd.print(termistor.get_data_termo(), DEC);
}

void setup() {
    lcd.init();
    lcd.backlight();
    Serial.begin(115200);
    pinMode(charge_pin_led_1, INPUT);
    pinMode(charge_pin_led_2, INPUT);
    
    ledcAttach(PWM_PIN, PWM_FREQ, PWM_RESOLUTION);
    
    current_gate = transistor.calculate_gate(target_brightness);
    ledcWrite(PWM_PIN, current_gate);
    
    delay(100);
    int initial_reading = get_stable_led_reading();
    led_filter.reset(initial_reading);
}

void loop() {
    static unsigned long last_regulation = 0;
    const unsigned long regulation_interval = 100;
    
    static unsigned long last_change = 0;
    if(millis() - last_change > 10000) {
        static bool increasing = true;
        if(increasing) {
            target_brightness += 100;
            if(target_brightness >= 3700) increasing = false;
        } else {
            target_brightness -= 100;
            if(target_brightness <= 1470) increasing = true;
        }
        last_change = millis();
        Serial.println("Target changed to: " + String(target_brightness));
    }
    
    if(millis() - last_regulation >= regulation_interval) {
        regulate_brightness();
        last_regulation = millis();
    }
    
    delay(10);
}*/









#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include "Arduino.h"
#include "Wire.h"
#include <FS.h>
#include <SD.h>
#include <sd_defines.h>
#include <sd_diskio.h>
#include <SPI.h>
#include <ESP8266_LCD_1602_RUS.h>
#include <font_LCD_1602_RUS.h>
#include <Preferences.h>
#include <vector>

// Для ESP32 core версии 3.x и новее
#define PWM_PIN 13          // ВАЖНО: замените 39 на любой доступный выходной пин (32, 33, 25 и т.д.)
#define PWM_FREQ 5000       // Частота 5 кГц
#define PWM_RESOLUTION 12   // 12 бит разрешение (значения 0-4095)

class Termistor{ // термистор в радиаторе
  const int n=100;
  public:
  Termistor(){
    pinMode(36, INPUT); // термистор
  }

  int get_data_termo(){  
    int sum = 0;
    for(int i=0; i<n; i++){
      sum+=analogRead(36);
    }
    return((int)(sum/n));
  } 
};

LCD_1602_RUS lcd(0x27, 20, 4);

class Transistor{
  private:
  static const int arr_size = 13;  // Размер массивов
  const int del_led_arr[arr_size] = {
      2970, 3000, 3100, 3190, 3230, 3315, 3430, 3530, 3650, 3760, 3884,
      4026, 4060
  };
  const int gate_arr[arr_size] = {
      4050, 4000, 3800, 3600, 3400, 3200,
      3000, 2800, 2600, 2400, 2200, 2000, 1900
  };
  const int pin_head_1 = 33; // пин делителя светодиода 
  const int pin_head_2 = 34; // второй пин делителя светодиода 
  const int pin_board = 36; // пин на плате
  int brightness = 0;
  bool first_iter = true;
  int brightness_now = -1;
  const int led_pin = 13;
  const int led_freq = 5000; // частота
  const int led_resolution = 12; // число бит сигнала
  const int num_iter_led = 10;
  bool stabilized = false;
  int type_step = 3;
  int gate_step = 20;
  int gate=0;
  bool del_head;
  public:
  void begin(){
    pinMode(pin_head_1, INPUT);
    pinMode(pin_head_2, INPUT);
    pinMode(pin_board, INPUT);
    ledcAttach(led_pin, led_freq, led_resolution);
    lcd.init();
    lcd.backlight();
    del_head = false;
  }

  /*void print_charge(int charge){ // часть метода print_battery, выводит только заряд в процентах
    lcd.setCursor(0, 0);
    lcd.print("    "); // очистка строки
    lcd.setCursor(0, 0);
    lcd.print(charge, DEC);
    lcd.print("%");
  }

  void print_led(int led){ // добавить второй аргумент - проценты выводить или мкМ
    //led_now_print = led;
    lcd.setCursor(13, 0);
    lcd.print("     ");
    lcd.setCursor(13, 0);
    lcd.print(led, DEC);
    
      lcd.setCursor(17, 0);
      lcd.print("mkM");
    
  }*/


  void set_brightness(int br){
    brightness = br;
  }

  int calculate_gate(int del_led) { // первичный расчет
    // Проверка граничных условий
    if (del_led <= del_led_arr[0]) return gate_arr[0];
    if (del_led >= del_led_arr[arr_size-1]) return gate_arr[arr_size-1];
    
    // Линейный поиск интервала (для малого размера массива эффективнее бинарного)
    for (int i = 0; i < arr_size - 1; i++) {
        int x1 = del_led_arr[i];
        int x2 = del_led_arr[i + 1];
        
        if (del_led >= x1 && del_led <= x2) {
            int y1 = gate_arr[i];
            int y2 = gate_arr[i + 1];
            
            // Линейная интерполяция с целочисленной арифметикой (без float)
            int gate = y1 + (y2 - y1) * (del_led - x1) / (x2 - x1);
            //long long numerator = static_cast<long long>(y2 - y1) * (del_led - x1);
            //int gate = y1 + static_cast<int>(numerator / (x2 - x1));
            return gate;
        }
    }
    return -1;  // fallback
  }

  int get_delitel_head(){ // вывод данных с делителя 12В, сюда добавить пересчет данных с делителя 12В в зависимости от данных с делителя светодиода
    int charge_sum_1 = 0;
    int charge_sum_2 = 0;
    //int charge_sum_3 = 0;
    for(int i=0; i<num_iter_led; i++){
      charge_sum_1+=analogRead(pin_head_1);
      charge_sum_2+=analogRead(pin_head_2);
      //charge_sum_3+=analogRead(charge_pin_led_3);
    }
    int result_1 = (int)(charge_sum_1/num_iter_led);
    int result_2 = (int)(charge_sum_2/num_iter_led);
    //int result_3 = (int)(charge_sum_3/num_iter_led);
    int result = (int)((result_1 + result_2)/2);
    return(result);
  }

  int get_delitel_board(){  
    int sum = 0;
    for(int i=0; i<num_iter_led; i++){
      sum+=analogRead(pin_board);
    }
    return((int)(sum/num_iter_led));
  } 

  void led_on(){
    del_head = true;
  }

  void led_off(){
    del_head = false;
  }

  int get_led_medium(){
    int sum_led = 0;
    int k=150;
    int percent_led = 0;
    for(int i=0; i<k; i++){
      if(del_head){
        sum_led+=get_delitel_head();
        //delay(50);
      } else{
        sum_led+=get_delitel_board();
      }
    } 
    percent_led = (int)(sum_led/k);
    return(percent_led);
  }

  void brightness_support(){
    if(first_iter){
      gate = calculate_gate(brightness);
      first_iter = false;
    } else{
      if(stabilized==false){
        Serial.println("k1");
        int delta = abs(brightness_now - brightness);
        switch(type_step){
          /*case 4:
            gate_step = 40;
            break;*/
          case 3:
            gate_step = 20;
            break;
          case 2:
            gate_step = 8;
            break;
          case 1:
            gate_step = 1;
            stabilized = true;
            break;
        }

        if(delta > 80){
          type_step = 80;
        }
        if((delta>40)&&(delta<=80)){
          type_step = 3;
        } 
        if((delta>8)&&(delta<=40)){
          type_step = 2;
        }
        if(delta<=8){
          type_step = 1;
        }
      }
      if(brightness_now<brightness){
        gate-=gate_step;
        Serial.println("k2");
      }
      if(brightness_now>brightness){
        if(gate<4090){
          gate+=gate_step;
          Serial.println("k3");
          //Serial.println("k6"); 
        }
       // Serial.print("k5 = "); 
        //Serial.println(brightness_now);
      }    
    }
    ledcWrite(led_pin, gate);
    //ledcWrite(led_pin, 2000);
    brightness_now = get_led_medium(); 
    print_led(brightness_now);   
  }
};

bool print_percents = false;
int convert_led_to_result(float medium) {
    medium = medium - 2000;
    // Исходные массивы для первой интерполяции
    const float x[] = {350, 361, 369, 375, 379.5, 388, 395, 402, 410, 416, 424, 430, 433, 443, 451, 
                      459, 464, 470, 480, 485, 490, 495, 507, 513, 521, 530, 535, 539, 
                      545, 550, 556, 562, 569, 577, 581, 594, 600, 608, 615, 622, 630, 
                      637, 645, 650, 655, 662, 666, 672, 674, 680};
    
    const float y[] = {33.8688, 50.803, 59.27, 65.317, 70.156, 84.671, 94.952, 105.839, 115.515, 127.007, 
                       140.312, 148.779, 156.037, 166.923, 187.486, 206.839, 211.678, 223.773, 242.522, 
                       256.432, 264.294, 272.762, 301.187, 313.283, 328.403, 345.942, 353.199, 362.271, 
                       377.996, 388.882, 404.002, 434.846, 437.871, 448.757, 451.78, 467.505, 472.949, 
                       497.745, 514.075, 529.800, 546.129, 562.458, 581.207, 589.673, 601.769, 615.680, 
                       621.728, 635.638, 638.057, 650.0};
    
    const int n = sizeof(x) / sizeof(x[0]);
    bool is_res = false;
    int res;
    if (medium <= x[0]) { // Проверка граничных значений
      res = y[0]; // Нижняя граница
      is_res = true;
    }
    if (medium >= x[n-1]) {
      res = (int)y[n-1];  //верхняя граница, если (int)y[n-1] - то не работает
      is_res = true;
    }
    if(!is_res){ // Поиск интервала, в котором находится medium
      is_res = true;
      for (int i = 0; i < n - 1; i++) {
        if (medium >= x[i] && medium <= x[i+1]) {
          float y_output = y[i] + (medium - x[i]) * (y[i+1] - y[i]) / (x[i+1] - x[i]); // Линейная интерполяция
          res = y_output;  // Преобразование в int
          break;
        }
      }
    }
    if(!is_res){ // Если не нашли интервал (не должно случиться)
      res = y[0];
    }
    if(print_percents){
      res = res/(y[n-1]/100);
    }
    return((int)res);
}


// Глобальные переменные
int led_now_print = 0;

int percent_led = 0;


 //const int charge_pin_led_1 = 33; // пин делителя светодиода 
  //const int charge_pin_led_2 = 34; // второй пин делителя светодиода 
/*LCD_1602_RUS lcd(0x27, 20, 4);

 void print_charge(int charge){ // часть метода print_battery, выводит только заряд в процентах
    lcd.setCursor(0, 0);
    lcd.print("    "); // очистка строки
    lcd.setCursor(0, 0);
    lcd.print(charge, DEC);
    lcd.print("%");
  }

  void print_led(int led){ // добавить второй аргумент - проценты выводить или мкМ
    led_now_print = led;
    lcd.setCursor(13, 0);
    lcd.print("     ");
    lcd.setCursor(13, 0);
    lcd.print(led, DEC);
    if(!print_percents){
      lcd.setCursor(17, 0);
      lcd.print("mkM");
    } else{
      if(led<10){
        lcd.setCursor(16, 0);
      } else if(led<100){
        lcd.setCursor(17, 0);
      } else{
        lcd.setCursor(18, 0);
      }
      lcd.print("% ");
      if(led<100){ // это надо, так как иначе будет АЖМИТЕ, а не НАЖМИТЕ
        lcd.print(" ");
      }
    }
  }*/

  /*int get_delitel_led(){ // вывод данных с делителя 12В, сюда добавить пересчет данных с делителя 12В в зависимости от данных с делителя светодиода
  int num_iter_led = 10;
    int charge_sum_1 = 0;
    int charge_sum_2 = 0;
    //int charge_sum_3 = 0;
    for(int i=0; i<num_iter_led; i++){
      charge_sum_1+=analogRead(charge_pin_led_1);
      charge_sum_2+=analogRead(charge_pin_led_2);
      //charge_sum_3+=analogRead(charge_pin_led_3);
    }
    int result_1 = (int)(charge_sum_1/num_iter_led);
    int result_2 = (int)(charge_sum_2/num_iter_led);
    //int result_3 = (int)(charge_sum_3/num_iter_led);
    int result = (int)((result_1 + result_2)/2);
    return(result);
  }*/

Transistor transistor;
Termistor termistor;

void setup() {
  //lcd.init();
  //lcd.backlight();
  Serial.begin(115200);
  transistor.begin();
  transistor.set_brightness(3450);
  transistor.led_on();
  /*pinMode(charge_pin_led_1, INPUT);
  pinMode(charge_pin_led_2, INPUT);*/
  // НОВЫЙ API: одна функция для настройки ШИМ на пине
  // Параметры: пин, частота, разрешение, канал (опционально)
  //ledcAttach(PWM_PIN, PWM_FREQ, PWM_RESOLUTION);
  
  //Serial.println("12-bit PWM initialized on pin 32");
}
int brightness = 4050;
int rost = true;
int n = 1;
int count = 0;
int sum = 0;
int gate=0;
int gate_step = 8; //2
int din_step=0;
bool first=true;
int type_step = 3; // 3 - большой, 1 маленький
//bool stabilized = false;
void loop() {
  /*if(first){
    gate = transistor.calculate_gate(brightness);
    first = false;
  } else{
    
    if(stabilized==false){
      int delta = abs(percent_led - brightness);
      switch(type_step){
        case 3:
          gate_step = 20;
          break;
        case 2:
          gate_step = 8;
          break;
        case 1:
          gate_step = 2;
          stabilized = true;
          break;
      }
      if(delta>40){
        type_step = 3;
        Serial.println("k3");
      } 
      if((delta>8)&&(delta<=40)){
        type_step = 2;
        Serial.println("k2");
      }
      if(delta<=8){
        type_step = 1;
        Serial.println("k1");
      }
    }
    if(percent_led<brightness){
      gate-=gate_step;
      Serial.print("k4 = ");
      Serial.println(percent_led);
    }
    if(percent_led>brightness){
      if(gate<4090){
        gate+=gate_step;
        Serial.println("k6"); 
      }
      Serial.print("k5 = "); 
      Serial.println(percent_led);
    }    
  }
  Serial.print("gate = ");
  Serial.println(gate);
  ledcWrite(PWM_PIN, gate); // gate

    int sum_first_led = 0;
    int k=150;
    for(int i=0; i<k; i++){
      sum_first_led+=get_delitel_led();
      //delay(50);
    }
    float medium_led = sum_first_led/k;  
    if(count<n){
      sum+=medium_led;
      count++;
    } 
    if(count==n){
      count=0;
      percent_led = (int)(sum/n);
      sum=0;
      //int percent_led = convert_led_to_result(percent_led);
      print_led(percent_led);
      lcd.setCursor(0, 2);
      lcd.print(termistor.get_data_termo(), DEC);
    }*/

    //percent_led = medium_led;
    //Serial.println(percent_led);
    transistor.brightness_support();
    delay(500);
}