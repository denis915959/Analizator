#include <Arduino.h>
#include <WiFi.h>
//#include <BleKeyboard.h>
#include <HTTPClient.h>
#include <Preferences.h>
//BleKeyboard bleKeyboard;

int disconnected=0;
int connected=0;
int callbacks_already_set=0;

#define SHUTTER_NONE 0
#define SHUTTER_BT_PHONE 1
#define SHUTTER_CANON_IR 2
#define SHUTTER_NIKON_IR 3
#define SHUTTER_PANASONIC_WIFI 4
#define SHUTTER_OLYMPUS_WIFI 5
#define SHUTTER_CANON_PTP_IP 6
#define SHUTTER_SONY_CAMERA_REMOTE_API 7
#define SHUTTER_NIKON_PTP_IP 8

typedef struct config_struct {  
  char ssid[32];      // your network SSID (name)
  char pass[32];   // your network password

  char camera_ip[32];
  char camera_ssid[32];
  char camera_pass[32];
  char esp32_ssid[32];
  char esp32_pass[32];

  int initial_delay=1000;
  int delay_after_shutter=2000;
  int delay_after_move=1000;
  int total_photos=20;
  int steps_to_move=2;
  int shutter_type=SHUTTER_BT_PHONE;
  char magic_number=7;
} config_struct;

config_struct config;

Preferences preferences;

#define MAIN_AP 0
#define CAMERA_AP 1

char final_string[4096];
char header_string[]="HTTP/1.1 200 OK\nContent-Type: text/html\nConnection: close\n\n<!DOCTYPE HTML>\n<html>";
char status_string[2048];
char ptp_read_buffer[1024];


WiFiServer server(80);
WiFiClient client;

char request_string[256];


//char config.camera_ssid[] = "E-M10MKII-P-BHKC69367";      // your network SSID (name)
//char config.camera_pass[] = "43452507";   // your network password



#define STEP_PIN 13
#define DIR_PIN 12
#define ENABLE_PIN 26
#define IR_LED_PIN 15
#define LIGHT_1_PIN 2
#define LIGHT_2_PIN 4

int light_1_state=0;
int light_2_state=0;

WiFiClient command_connection;
WiFiClient event_connection;
uint32_t sessionId;

#define InitRequestEnd 1
#define InitResponseEnd 0x10000

enum Type
{
  T_None,
  T_InitRequest,
  T_InitResponse,
  T_EventRequest,
  T_EventResponse,
  T_InitFail,
  T_CmdRequest,
  T_CmdResponse,
  T_Event,
  T_DataStart,
  T_Data,
  T_CancelTransaction,
  T_DataEnd,
};

enum Code
{
  C_GetPropDesc = 0x1014,
  C_GetProp = 0x1015,
  C_SetProp = 0x1016,
  C_GetAllPropsDesc = 0x9614,
  C_Open = 0x1002,
  C_Close = 0x1003,
  C_Mode = 0xD604
};

struct  __attribute__((packed)) ptpip_header
{
  uint32_t length;
  uint32_t type;
};

struct  __attribute__((packed)) init_request
{
  struct ptpip_header header;
  uint8_t guid[16];
  uint8_t name[16];//fixed size name because cba
  uint16_t end;
  
};

struct  __attribute__((packed)) init_response
{
  struct ptpip_header header;
  uint16_t session;
  uint8_t camera[16];
  uint32_t zerobytes;
  uint32_t end;
};

struct  __attribute__((packed)) event_request
{
  struct ptpip_header header;
  uint32_t code;
};

struct  __attribute__((packed)) event_response
{
  struct ptpip_header header;
};

struct  __attribute__((packed)) cmd_request
{
  struct ptpip_header header;
  uint32_t flag;
  uint16_t code;
  uint32_t transactionid;
};

struct  __attribute__((packed)) cmd_open_request
{
  struct cmd_request cmd;
  uint32_t param;
};

struct  __attribute__((packed)) cmd_set_param_16b
{
  struct cmd_request cmd;
  uint32_t prop;
  uint32_t value;
};


void print_hex_string(char* start, int len)
{
  int i;

  for(i=0;i<len;i++)
  {
    //Serial.print(start[i],HEX);
   // Serial.print(",");
  }
  //Serial.println("");
}

void flush_events_buffer()
{
  char str[128];
  int bytes;
  int total_read=0;
  
  while(1)
  {
    bytes = event_connection.readBytes((uint8_t*)str, 100);
    total_read+=bytes;
    if(!bytes)break;
  }

 // Serial.print("In flush events buffer, we read this many bytes:");
 // Serial.println(total_read);

}

uint8_t *cptpipGetResponse(WiFiClient which_connection) {
    struct ptpip_header header;
    int tries = 0;

    while (!which_connection.available()) {
        delay(100);
        tries++;
        if (tries > 30) return NULL;
    }

    if (which_connection.readBytes((uint8_t*)&header, sizeof(header)) != sizeof(header)) {
        return NULL;
    }

    uint8_t *response = (uint8_t*)malloc(header.length + 1);
    if (!response) return NULL;

    memcpy(response, &header, sizeof(header));
    int bytes_read = sizeof(header);

    while (bytes_read < header.length) {
        int currentBytes = which_connection.readBytes(response + bytes_read, header.length - bytes_read);
        if (currentBytes <= 0) break;
        bytes_read += currentBytes;
    }

    response[header.length] = '\0';
    return response;
}

bool cptpipInitEventSocket() {
    bool result = false;
    
    struct event_request request;
    request.header.length = sizeof(request);
    request.header.type = T_EventRequest;
    request.code = sessionId;
    
    if (event_connection.write((uint8_t*)&request, request.header.length)) {
        uint8_t *response = cptpipGetResponse(event_connection);
        if (response) {
            struct ptpip_header *header = (struct ptpip_header *)response;
            if (header->type == T_EventResponse && header->length == sizeof(struct event_response)) {
                result = true;
            }
            free(response); // ОСВОБОЖДАЕМ ПАМЯТЬ!
        }
    }
    return result;
}

bool cptpipOpenSession() {
    bool result = false;
    
    struct cmd_open_request request;
    request.cmd.header.length = sizeof(request);
    request.cmd.header.type = T_CmdRequest;
    request.cmd.flag = 1;
    request.cmd.code = C_Open;
    request.cmd.transactionid = sessionId;
    request.param = 1;
    
    if (command_connection.write((uint8_t*)&request, request.cmd.header.length) == request.cmd.header.length) {
        uint8_t *response = cptpipGetResponse(command_connection);
        if (response) {
            struct ptpip_header *header = (struct ptpip_header *)response;
            if (header->type == T_CmdResponse) {
                uint16_t response_code = *((uint16_t*)(response + 16)); // Смещение для response кода
                if (response_code == 0x2001) {
                    result = true;
                }
            }
            free(response);
        }
    }
    return result;
}


uint16_t send_ptp_command_no_arg(uint16_t command)
{  
  uint16_t response=send_ptp_command_1_arg(command,1);
  return response;
}

uint16_t send_ptp_command_1_arg(uint16_t command, int arg) {
    uint16_t response_code = 0;

    if (!command_connection || !command_connection.connected()) {
        return 0;
    }

    struct cmd_open_request request;
    request.cmd.header.length = sizeof(request);
    request.cmd.header.type = T_CmdRequest;
    request.cmd.flag = 1;
    request.cmd.code = command;
    request.cmd.transactionid = sessionId;
    request.param = arg;

    if (command_connection.write((uint8_t*)&request, request.cmd.header.length) == request.cmd.header.length) {
        uint8_t *response = cptpipGetResponse(command_connection);
        if (response) {
            response_code = *((uint16_t*)(response + 16));
            free(response);
        }
    }
    return response_code;
}

int connect_ptpip(const char* camera_ip) {
    bool result = false;

    command_connection.connect(camera_ip, 15740);
    if (!command_connection.connected()) {
        return 0;
    }

    struct init_request request;
    memset(&request, 0, sizeof(request));
    request.header.length = sizeof(request);
    request.header.type = T_InitRequest;
    strcpy((char*)request.guid, "ESP32Cam");
    
    for (uint8_t i = 0; i < 7; ++i) {
        request.name[i*2] = 'e';
        request.name[i*2 + 1] = 's';
    }
    request.end = InitRequestEnd;

    if (command_connection.write((uint8_t*)&request, request.header.length) == request.header.length) {
        uint8_t *response = cptpipGetResponse(command_connection);
        if (response) {
            struct ptpip_header *header = (struct ptpip_header *)response;
            if (header->type == T_InitResponse) {
                struct init_response *initresponse = (struct init_response *)response;
                sessionId = initresponse->session;
                result = true;
                Serial.print("Session ID: ");
                Serial.println(sessionId);
            }
            free(response);
        }
    }

    if (!result) return -1;

    event_connection.connect(camera_ip, 15740);
    if (!event_connection.connected()) {
        return 0;
    }

    if (!cptpipInitEventSocket()) {
        return 0;
    }

    if (!cptpipOpenSession()) {
        return 0;
    }

    Serial.println("PTP/IP соединение успешно!");
    return result;
}

int canon_set_property_value(int property, int value) {
    char operation_buffer[18] = {0x12, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 
                                 0x02, 0x00, 0x00, 0x00, 0x10, 0x91, 0x00, 0x00, 0x00, 0x00};
    *((uint32_t*)operation_buffer + 4) = sessionId;
    
    char data_buffer[20] = {0x14, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 
                            0x18, 0x00, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    *((uint32_t*)data_buffer + 2) = sessionId;
    
    char end_data_buffer[24] = {0x18, 0x00, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x00, 
                                0x18, 0x00, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x00, 
                                0x02, 0xd1, 0x00, 0x00, 0x65, 0x00, 0x00, 0x00};
    *((uint32_t*)end_data_buffer + 2) = sessionId;
    *((uint32_t*)end_data_buffer + 4) = property;
    *((uint32_t*)end_data_buffer + 5) = value;

    if (command_connection.write((uint8_t*)&operation_buffer, 18) != 18) return 0;
    if (command_connection.write((uint8_t*)&data_buffer, 20) != 20) return 0;
    if (command_connection.write((uint8_t*)&end_data_buffer, 24) != 24) return 0;

    uint8_t *response = cptpipGetResponse(command_connection);
    if (response) {
        free(response);
        return 1;
    }
    return 0;
}


bool ptp_canon_shoot(int cur_shot) {
    Serial.print("Снимок #");
    Serial.println(cur_shot + 1);

    if (!command_connection || !command_connection.connected()) {
        Serial.println("Нет соединения, переподключение...");
        if (connect_ptpip(config.camera_ip)) {
            canon_set_property_value(0xd1b0, 8);
            canon_set_property_value(0xd11c, 0x2);
            send_ptp_command_no_arg(0x9114);
            send_ptp_command_no_arg(0x9115);
        } else {
            Serial.println("Ошибка переподключения!");
            return false;
        }
    }

    // Отправка команды на съемку
    int retries = 0;
    while (send_ptp_command_no_arg(0x9128) == 0x2019 && retries < 30) {
        delay(100);
        retries++;
        Serial.print(".");
    }
    
    if (retries >= 30) {
        Serial.println("Таймаут: камера занята");
        return false;
    }

    send_ptp_command_no_arg(0x9129);
    
    if ((cur_shot % 5) == 0) {
        flush_events_buffer();
    }
    
    Serial.println(" -> OK");
    return true;
}











const char* camera_ssid = "EOS4000D -375_Canon0A";  // SSID вашей камеры
const char* camera_password = "63985231";   // Пароль с экрана камеры
const char* camera_ip = "192.168.1.2";        // IP камеры (обычно 192.168.1.1)


void setup() {
    Serial.begin(115200);
    Serial.println("ESP32 старт!");
    
    WiFi.begin(camera_ssid, camera_password);
    Serial.print("Подключение к Wi-Fi камеры");
    
    int attempts = 0;
    while (WiFi.status() != WL_CONNECTED && attempts < 30) {
        delay(500);
        Serial.print(".");
        attempts++;
    }
    Serial.println();
    
    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("Подключено к Wi-Fi камеры!");
        Serial.print("IP адрес ESP32: ");
        Serial.println(WiFi.localIP());
        
        if (connect_ptpip(camera_ip)) {
            Serial.println("PTP/IP соединение установлено!");
            
            Serial.println("Настройка свойств камеры...");
            if (canon_set_property_value(0xd1b0, 8)) {
                Serial.println("  Live View установлен");
            } else {
                Serial.println("  Ошибка установки Live View!");
            }
            
            if (canon_set_property_value(0xd11c, 0x2)) {
                Serial.println("  SD карта установлена как место сохранения");
            } else {
                Serial.println("  Ошибка установки места сохранения!");
            }
            
            Serial.println("Установка удаленного режима...");
            uint16_t resp1 = send_ptp_command_no_arg(0x9114);
            Serial.print("  SetRemoteMode ответ: 0x");
            Serial.println(resp1, HEX);
            
            uint16_t resp2 = send_ptp_command_no_arg(0x9115);
            Serial.print("  SetEventMode ответ: 0x");
            Serial.println(resp2, HEX);
            
            Serial.println("Камера готова к съемке!");
        } else {
            Serial.println("Ошибка PTP/IP соединения!");
        }
    } else {
        Serial.println("Не удалось подключиться к Wi-Fi камеры!");
    }
}

void loop() {
    static int shot_counter = 0;
    Serial.print("Цикл #");
    Serial.println(shot_counter + 1);
    
    if (command_connection.connected()) {
        Serial.println("Попытка съемки...");
        
        // Тестовая команда - просто проверка связи
        uint16_t test_resp = send_ptp_command_no_arg(0x1002); // OpenSession
        Serial.print("Тестовая команда ответ: 0x");
        Serial.println(test_resp, HEX);
        
        // Если тест прошел, делаем снимок
        if (test_resp == 0x2001) {
            ptp_canon_shoot(shot_counter);
            shot_counter++;
        } else {
            Serial.println("Камера не отвечает на тестовую команду!");
        }
    } else {
        Serial.println("Нет соединения, переподключение...");
        if (connect_ptpip(camera_ip)) {
            Serial.println("Переподключено!");
        } else {
            Serial.println("Ошибка переподключения!");
        }
    }
    
    delay(2000);
}