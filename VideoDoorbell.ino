// ESP32C3FN4 SuperMini Board
// =====================================================================================
// Arduino IDE settings:
//   - Board: ESP32C3 Dev Module
//   - ESP CDC On Boot: Enabled
//   - CPU Frequency: 80MHz (WiFi)
//   - Core Debug Level: None
//   - Erase All Flash Before Sketch Upload: Disabled
//   - Flash frequency: 80Mhz
//   - Flash Mode: QIO
//   - Flash Size: 4MB (32Mb)
//   - JTAG Adapter: Disabled
//   - Partition Scheme: No FS 4MB (2MB APP x2)
//   - Upload Speed: 921600
//   - Zigbee Mode: Disabled
//   - Programmer: Esptool
// =====================================================================================


#include <HomeSpan.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <SpanRollback.h>
#include <WiFi.h>


/**************************************************************************************/
/*                                  Firmware version                                  */

const char* const FIRMWARE_VERSION = "1.0.4.0";

/**************************************************************************************/


/**************************************************************************************/
/*                                  Pins  definition                                  */

// HomeSpan status LED pin.
#define STATUS_LED_PIN      GPIO_NUM_8
// HomeSpan control button pin.
#define CONTROL_PIN         GPIO_NUM_9

// The doorbell button input pin (radio signal)
#define BELL_BUTTON_PIN     GPIO_NUM_3
// The doorbell signal pin (wired to the sound chip)
#define BELL_SIGNAL_PIN     GPIO_NUM_10

/**************************************************************************************/


/**************************************************************************************/
/*                                 Hardware constants                                 */

// The doorbell button signal duration in milliseconds.
constexpr uint32_t BELL_BUTTON_SIGNAL_DURATION = 500;
// The doorbell play signal duration in milliseconds.
constexpr uint32_t BELL_SIGNAL_DURATION = 250;

/**************************************************************************************/


/**************************************************************************************/
/*                               MQTT broker  constants                               */

// Default MQTT server port. Used when no port is stored in NVS yet.
constexpr uint16_t MQTT_SERVER_PORT = 1883;
// MQTT client ID.
const char* const MQTT_DOORBELL_CLIENT_ID = "DroneTales Doorbell";
// Camera UI MQTT doorbell topic.
const char* const MQTT_DOORBELL_TOPIC = "doorcam/bell";
// Camera UI MQTT doorbell ring message.
const char* const MQTT_DOORBELL_MESSAGE = "RING";

/**************************************************************************************/


/**************************************************************************************/
/*                              MQTT settings  constants                              */

// Maximum length of a single MQTT setting including the terminating zero.
constexpr uint8_t MQTT_SETTING_MAX_LEN = 64;

// Timeout in seconds used by the broker connection test.
constexpr uint16_t MQTT_TEST_TIMEOUT = 3;

// NVS namespace that holds the MQTT server configuration.
const char* const MQTT_NVS_NAMESPACE = "vdmqtt";

// NVS keys used to store the MQTT server configuration.
const char* const MQTT_NVS_KEY_SERVER = "server";
const char* const MQTT_NVS_KEY_PORT = "port";
const char* const MQTT_NVS_KEY_USER = "user";
const char* const MQTT_NVS_KEY_PASSWORD = "pass";

/**************************************************************************************/


/**************************************************************************************/
/*                                     Data types                                     */

// MQTT server configuration. An empty server means that MQTT is not configured and
// the doorbell does not connect to any broker.
struct MQTT_SETTINGS
{
    char        Server[MQTT_SETTING_MAX_LEN];
    uint16_t    Port;
    char        User[MQTT_SETTING_MAX_LEN];
    char        Password[MQTT_SETTING_MAX_LEN];
};

/**************************************************************************************/


/**************************************************************************************/
/*                                  Global variables                                  */

// The doorbell sound enabling flag. True if the doorbell sound is enabled. False if
// the doorbell sound is disabled.
volatile bool SoundEnabled = true;

// The doorbell signal processing task handle.
TaskHandle_t DoorbellSignalTaskHandle = nullptr;
// The doorbell MQTT processing task handle.
TaskHandle_t DoorbellMqttTaskHandle = nullptr;

// The WiFi client instance.
WiFiClient NetClient;

// Current MQTT broker settings.
MQTT_SETTINGS MqttSettings;

/**************************************************************************************/


/**************************************************************************************/
/*                             Virtual  Doorbell switches                             */

// Virtual doorbell switch used to control doorbell sound.
struct DoorbellSwitch : Service::Switch
{
    SpanCharacteristic* Switch;
    
    DoorbellSwitch() : Service::Switch()
    {
        // Default is true (bell is turned on) and we store current value in NVS.
        Switch = new Characteristic::On(true, true);
        // Get current states.
        SoundEnabled = Switch->getVal();
    }
    
    bool update()
    {
        // Get the current switch state and store it in the global flag.
        SoundEnabled = Switch->getNewVal();
        return true;
    }
};

/**************************************************************************************/


/**************************************************************************************/
/*                                 Doorbell functions                                 */

// Doorbell signal interrupt handler.
void IRAM_ATTR RingInterrupt()
{
    // The previous level state. True if the previous level was HIGH. False - if LOW.
    static bool WasHigh = false;
    // Last time when level changed from LOW to HIGH.
    static uint32_t LastMillis = 0;

    // Read the ring signal pin.
    bool NowHigh = (digitalRead(BELL_BUTTON_PIN) == HIGH);

    // If the current level is HIGH and the previous was LOW
    // (the level changed from LOW to HIGH)...
    if (NowHigh && !WasHigh)
    {
        // Set previous state to the current one (HIGH).
        WasHigh = true;
        // Remember time when level changed to high.
        LastMillis = millis();
        // Exit from ISR as we need to wait when it downs from HIGH to LOW.
        return;
    }

    // If the previous level was HIGH and the current is LOW
    // (the level changed from HIGH to LOW)...
    if (WasHigh && !NowHigh)
    {
        // Reset the previous state to the current one (LOW).
        WasHigh = false;
        // Now calculate the pulse duration and if it looks like bell signal
        // duration set the ringing flag.
        uint32_t CurrentMillis = millis(); // We need this to be able to use unsigned values.
        // If pulse duration is correct then notify (resume) ring processing task.
        if ((CurrentMillis - LastMillis) >= BELL_BUTTON_SIGNAL_DURATION)
        {
            // It is guaranteed that the task handle is valid because we attached interrupts
            // after task created and started.
            // First notify MQTT task, then signal one.
            if (DoorbellMqttTaskHandle != nullptr)
                xTaskNotifyFromISR(DoorbellMqttTaskHandle, 0, eNoAction, NULL);
            if (DoorbellSignalTaskHandle != nullptr)
                xTaskNotifyFromISR(DoorbellSignalTaskHandle, 0, eNoAction, NULL);
        }
    }
}

// Doorbell MQTT processing task function.
void DoorbellMqttTask(void* pvParameters)
{
    // Configure MQTT client.
    PubSubClient MqttClient(NetClient);
    // Apply the MQTT server configuration loaded at startup.
    MqttClient.setServer(MqttSettings.Server, MqttSettings.Port);

    // Empty user name or password must be passed as NULL. Otherwise PubSubClient
    // sends empty credentials to the broker.
    const char* const MqttUser = (MqttSettings.User[0] != '\0') ? MqttSettings.User : nullptr;
    const char* const MqttPassword =
        (MqttSettings.Password[0] != '\0') ? MqttSettings.Password : nullptr;

    while (true)
    {
        // Wait for doorbell signal notification.
        xTaskNotifyWait(0, 0, nullptr, portMAX_DELAY);

        // Do nothing if the MQTT broker is not configured.
        if (MqttSettings.Server[0] == '\0')
            continue;

        // Make sure we are connected to Wi-Fi network.
        if (WiFi.status() != WL_CONNECTED)
            continue;

        // MQTT client is disconnected by default. So first we have to connect.
        if (MqttClient.connect(MQTT_DOORBELL_CLIENT_ID, MqttUser, MqttPassword))
        {
            // Now we can send a MQTT message about doorbell ring.
            MqttClient.publish(MQTT_DOORBELL_TOPIC, MQTT_DOORBELL_MESSAGE);
            // Close connection because we do not need it.
            MqttClient.disconnect();
        }
    }
}

// Doorbell signal processing task function.
void DoorbellSignalTask(void* pvParameters)
{
    while (true)
    {
        xTaskNotifyWait(0, 0, nullptr, portMAX_DELAY);

        // Once notification send and the doorbell sound is enabled we can
        // play the doorbell sound.
        if (SoundEnabled)
        {
            digitalWrite(BELL_SIGNAL_PIN, HIGH);
            delay(BELL_SIGNAL_DURATION);
            digitalWrite(BELL_SIGNAL_PIN, LOW);
        }
    }
}

/**************************************************************************************/


/**************************************************************************************/
/*                           MQTT settings helper functions                           */

// Check whether the specified settings are the same as the current ones.
bool IsSameMqttSettings(const MQTT_SETTINGS& Settings)
{
    return (Settings.Port == MqttSettings.Port &&
            strcmp(Settings.Server, MqttSettings.Server) == 0 &&
            strcmp(Settings.User, MqttSettings.User) == 0 &&
            strcmp(Settings.Password, MqttSettings.Password) == 0);
}

// Try to connect to the broker using the specified configuration. Returns true if the
// connection was established; the last PubSubClient state is stored in State.
bool TestMqttConnection(const MQTT_SETTINGS& Settings, int32_t& State)
{
    WiFiClient Client;
    PubSubClient MqttClient(Client);

    // Empty user name or password must be passed as NULL. Otherwise PubSubClient
    // sends empty credentials to the broker.
    const char* User = (Settings.User[0] != '\0') ? Settings.User : nullptr;
    const char* Password = (Settings.Password[0] != '\0') ? Settings.Password : nullptr;

    // Set MQTT connection parameters.
    MqttClient.setServer(Settings.Server, Settings.Port);
    MqttClient.setSocketTimeout(MQTT_TEST_TIMEOUT);

    // Try to connect to MQTT broker.
    MqttClient.connect(MQTT_DOORBELL_CLIENT_ID, User, Password);
    // Read the connection state anyway.
    State = MqttClient.state();
    // If was connected then disconnect.
    if (State == MQTT_CONNECTED)
        MqttClient.disconnect();
    // Do not forget to close the WiFi connection.
    Client.stop();

    return (State == MQTT_CONNECTED);
}

// Return a human-readable description of the PubSubClient state code.
const char* MqttClientStateToText(const int32_t State)
{
    switch (State)
    {
        case MQTT_CONNECTION_TIMEOUT:
            return "no response from the broker";
        case MQTT_CONNECTION_LOST:
            return "connection lost";
        case MQTT_CONNECT_FAILED:
            return "cannot connect to the broker";
        case MQTT_DISCONNECTED:
            return "not connected";
        case MQTT_CONNECTED:
            return "connected";
        case MQTT_CONNECT_BAD_PROTOCOL:
            return "broker rejected the protocol version";
        case MQTT_CONNECT_BAD_CLIENT_ID:
            return "broker rejected the client ID";
        case MQTT_CONNECT_UNAVAILABLE:
            return "broker is unavailable";
        case MQTT_CONNECT_BAD_CREDENTIALS:
            return "bad user name or password";
        case MQTT_CONNECT_UNAUTHORIZED:
            return "not authorized";
        default:
            return "unknown error";
    }
}

/**************************************************************************************/


/**************************************************************************************/
/*                         MQTT settings management functions                         */

// Erases MQTT settings in the NVS.
bool EraseMqttSettings()
{
    Preferences Prefs;
    bool Success = Prefs.begin(MQTT_NVS_NAMESPACE, false);
    if (Success)
    {
        Success = Prefs.clear();
        Prefs.end();
    }
    return Success;
}

// Loads the MQTT broker settings from NVS. Values that are not stored yet keep
// their default values. An empty server means that MQTT is not configured.
void LoadMqttSettings()
{
    memset(&MqttSettings, 0, sizeof(MQTT_SETTINGS));
    MqttSettings.Port = MQTT_SERVER_PORT;

    // Open the NVS namespace. It does not exist on a fresh device, so nothing is read
    // and the default values stay in use.
    Preferences Prefs;
    if (!Prefs.begin(MQTT_NVS_NAMESPACE, false))
        return;

    if (Prefs.isKey(MQTT_NVS_KEY_SERVER))
    {
        Prefs.getString(MQTT_NVS_KEY_SERVER, MqttSettings.Server,
            sizeof(MqttSettings.Server));
    }

    if (Prefs.isKey(MQTT_NVS_KEY_PORT))
    {
        // Ignore invalid (zero) port values.
        uint16_t Port = Prefs.getUShort(MQTT_NVS_KEY_PORT, MQTT_SERVER_PORT);
        if (Port != 0)
            MqttSettings.Port = Port;
    }

    if (Prefs.isKey(MQTT_NVS_KEY_USER))
    {
        Prefs.getString(MQTT_NVS_KEY_USER, MqttSettings.User,
            sizeof(MqttSettings.User));
    }

    if (Prefs.isKey(MQTT_NVS_KEY_PASSWORD))
    {
        Prefs.getString(MQTT_NVS_KEY_PASSWORD, MqttSettings.Password,
            sizeof(MqttSettings.Password));
    }

    Prefs.end();
}

// Store the MQTT server configuration in NVS.
bool SaveMqttSettings(const MQTT_SETTINGS& Settings)
{
    Preferences Prefs;

    if (!Prefs.begin(MQTT_NVS_NAMESPACE, false))
        return false;

    Prefs.putString(MQTT_NVS_KEY_SERVER, Settings.Server);
    Prefs.putUShort(MQTT_NVS_KEY_PORT, Settings.Port);
    Prefs.putString(MQTT_NVS_KEY_USER, Settings.User);
    Prefs.putString(MQTT_NVS_KEY_PASSWORD, Settings.Password);

    Prefs.end();
    return true;
}

/**************************************************************************************/


/**************************************************************************************/
/*                                CLI helper functions                                */

// Check whether the specified string is a valid IPv4 address. Host names are not
// supported by the MQTT client, so the broker address must be an IPv4 address.
bool IsIpAddressValid(const char* const Str)
{
    // IPAddress::fromString() also accepts IPv6, so reject anything with a colon.
    IPAddress Addr;
    return (Addr.fromString(Str) && strchr(Str, ':') == nullptr);
}

// Check whether the specified character is a space character.
bool IsSpaceChar(const char c)
{
    return (c == ' ' || c == '\t');
}

// Trim leading and trailing space characters from the string. Returns the trimmed
// string which is a part of the specified buffer.
char* TrimSpaces(char* Str)
{
    while (IsSpaceChar(*Str))
        Str++;

    char* End = Str + strlen(Str);
    while (End > Str && IsSpaceChar(End[-1]))
        End--;
    *End = '\0';
    
    return Str;
}

// Restart the device after the CLI output has been flushed.
void Reboot()
{
    Serial.flush();
    delay(100);
    ESP.restart();
}

/**************************************************************************************/


/**************************************************************************************/
/*                                   CLI  functions                                   */

// Ask for the MQTT server address. Returns false if the whole configuration must be
// cancelled because the server address is not set.
bool ReadMqttServerAddress(char* Server)
{
    while (true)
    {
        Serial.printf("  Server IP [%s]: ", MqttSettings.Server);
        Serial.flush();

        // The buffer must be cleared: readSerial() does not touch it on an empty line.
        char Buf[MQTT_SETTING_MAX_LEN] = { 0 };
        Utils::readSerial(Buf, MQTT_SETTING_MAX_LEN - 1);

        // Trim spaces.
        char* Value = TrimSpaces(Buf);

        // Empty or only spaces input keeps the current value.
        if (Value[0] == '\0')
        {
            snprintf(Server, MQTT_SETTING_MAX_LEN, "%s", MqttSettings.Server);
            break;
        }

        if (!IsIpAddressValid(Value))
        {
            Serial.println("  *** Invalid IPv4 address.");
            continue;
        }

        snprintf(Server, MQTT_SETTING_MAX_LEN, "%s", Value);
        break;
    }

    if (Server[0] == '\0')
    {
        Serial.println("  *** Server IP is required. Nothing changed.");
        return false;
    }

    return true;
}

// Ask for the MQTT server port. Empty input keeps the current value.
uint16_t ReadMqttServerPort()
{
    while (true)
    {
        Serial.printf("  Port [%u]: ", (unsigned int)MqttSettings.Port);
        Serial.flush();

        // The buffer must be cleared: readSerial() does not touch it on an empty line.
        char Buf[MQTT_SETTING_MAX_LEN] = { 0 };
        Utils::readSerial(Buf, MQTT_SETTING_MAX_LEN - 1);

        char* Value = TrimSpaces(Buf);
        if (Value[0] == '\0')
            return MqttSettings.Port;

        char* End = nullptr;
        long Number = strtol(Value, &End, 10);
        if (End == Value || *End != '\0' || Number < 1 || Number > 65535)
        {
            Serial.println("  *** Invalid port. Use a number from 1 to 65535.");
            continue;
        }

        return (uint16_t)Number;
    }
}

// Ask for the MQTT credential. Empty input keeps the current value; input of spaces
// only clears it.
void ReadMqttCredential(const char* const Title, const char* const Current, char* Dest)
{
    if (Current[0] != '\0')
        Serial.printf("  %s [%s] (space to clear): ", Title, Current);
    else
        Serial.printf("  %s [%s]: ", Title, Current);
    Serial.flush();

    // The buffer must be cleared: readSerial() does not touch it on an empty line.
    char Buf[MQTT_SETTING_MAX_LEN] = { 0 };
    Utils::readSerial(Buf, MQTT_SETTING_MAX_LEN - 1);

    // Empty input keeps the current value.
    if (Buf[0] == '\0')
    {
        snprintf(Dest, MQTT_SETTING_MAX_LEN, "%s", Current);
        return;
    }

    // Input of spaces only clears the value.
    char* Value = TrimSpaces(Buf);
    if (Value[0] == '\0')
    {
        Dest[0] = '\0';
        return;
    }

    snprintf(Dest, MQTT_SETTING_MAX_LEN, "%s", Value);
}

/**************************************************************************************/


/**************************************************************************************/
/*                                CLI command handlers                                */

// Handle the '@M' CLI command. Asks for the MQTT server configuration, checks the
// broker connection, stores the configuration and restarts the device.
void ConfigCommandHandler(const char* Buf)
{
    Serial.println("\n*** MQTT Configuration ***");
    Serial.println("Press Enter to keep the current value.");
    Serial.println();

    // Collect the new configuration.
    MQTT_SETTINGS Draft;
    memset(&Draft, 0, sizeof(MQTT_SETTINGS));

    if (!ReadMqttServerAddress(Draft.Server))
        return;

    Draft.Port = ReadMqttServerPort();
    ReadMqttCredential("User name", MqttSettings.User, Draft.User);

    // A password without a user name is not supported, so the password is cleared
    // and not requested in that case.
    if (Draft.User[0] == '\0')
        Draft.Password[0] = '\0';
    else
        ReadMqttCredential("Password", MqttSettings.Password, Draft.Password);

    // Nothing to do if the settings have not been changed.
    if (IsSameMqttSettings(Draft))
    {
        Serial.println("\n  Nothing changed.");
        return;
    }

    // Check the broker connection unless there is no Wi-Fi.
    bool Connected = (WiFi.status() == WL_CONNECTED);
    if (!Connected)
        Serial.println("\n  *** Wi-Fi is not connected.");
    else
    {
        Serial.printf("\n  Checking %s:%u... ", Draft.Server, (unsigned int)Draft.Port);
        Serial.flush();

        int32_t State = 0;
        Connected = TestMqttConnection(Draft, State);
        if (Connected)
            Serial.println("OK");
        else
        {
            Serial.printf("failed\n  *** %s (%d).\n", MqttClientStateToText(State),
                (int)State);
        }
    }

    // Ask whether to save the configuration if the connection check failed.
    if (!Connected)
    {
        Serial.print("\n  Save anyway? (y/N): ");
        Serial.flush();

        // The buffer must be cleared: readSerial() does not touch it on an empty line.
        char Answer[MQTT_SETTING_MAX_LEN] = {0};
        Utils::readSerial(Answer, MQTT_SETTING_MAX_LEN - 1);

        char* AnswerValue = TrimSpaces(Answer);
        if (AnswerValue[0] != 'y' && AnswerValue[0] != 'Y')
        {
            Serial.println("  Configuration is NOT saved.");
            return;
        }
    }

    // Store the configuration. It is applied after the device restarts.
    if (!SaveMqttSettings(Draft))
    {
        Serial.println("\n  *** Failed to save the configuration.");
        return;
    }

    Serial.println("\n  Configuration saved. Restarting...");
    Reboot();
}

// Handle the '@T' CLI command. Erases the stored MQTT server configuration and
// restarts the device.
void ResetCommandHandler(const char* Buf)
{
    // Nothing to erase if MQTT is not configured.
    if (MqttSettings.Server[0] == '\0')
    {
        Serial.println("\n  MQTT is not configured.");
        return;
    }

    // Try to erase the MQTT settings.
    Serial.println("\n  Erasing the MQTT settings...");
    if (!EraseMqttSettings())
    {
        // If failed print a message and return.
        Serial.println("  *** Failed to erase the MQTT settings.");
        return;
    }
    // If successful print a message and reboot.
    Serial.println("  MQTT settings erased. Restarting...");
    Reboot();
}

/**************************************************************************************/


/**************************************************************************************/
/*                                OTA helper functions                                */

bool IsOtaPending()
{
    const esp_partition_t* Running = esp_ota_get_running_partition();
    esp_ota_img_states_t State;
    return (Running != nullptr &&
           esp_ota_get_state_partition(Running, &State) == ESP_OK &&
           State == ESP_OTA_IMG_PENDING_VERIFY);
}

// Mark the OTA image as valid once HomeSpan reaches its first polling pass. By that
// time the sketch has started and HomeSpan has completed its initialization; network
// availability is not a criterion for a working firmware.
void MarkOtaValid()
{
    homeSpan.markSketchOK();
}

/**************************************************************************************/


/**************************************************************************************/
/*                                 Arduino  functions                                 */

// Arduino initialization routine.
void setup()
{
    // Initialize debug UART.
    Serial.begin(115200);

    // Load the MQTT server configuration from NVS. The server is empty until the
    // broker address is stored, so MQTT stays disabled on a fresh device.
    LoadMqttSettings();
    if (MqttSettings.Server[0] == '\0')
        Serial.println("MQTT: not configured, ring notifications are disabled");

    // Initialize pins door bell pins.
    pinMode(BELL_SIGNAL_PIN, OUTPUT);
    pinMode(BELL_BUTTON_PIN, INPUT_PULLDOWN);
    digitalWrite(BELL_SIGNAL_PIN, LOW);

    // Initialize HomeSpan pins
    pinMode(CONTROL_PIN, INPUT);
    pinMode(STATUS_LED_PIN, OUTPUT);
    digitalWrite(STATUS_LED_PIN, HIGH);

    // Initialize HomeSpan.
    homeSpan.setControlPin(CONTROL_PIN);
    homeSpan.setStatusPin(STATUS_LED_PIN);
    homeSpan.setPairingCode("83278456");
    homeSpan.setSketchVersion(FIRMWARE_VERSION);
    homeSpan.setPollingCallback(MarkOtaValid);
    homeSpan.enableOTA();
    homeSpan.begin(Category::Bridges, "DroneTales Video Doorbell Bridge", "Doorbell");

    // Add the MQTT configuration commands to the HomeSpan CLI.
    new SpanUserCommand('M', "configure the MQTT server", ConfigCommandHandler);
    new SpanUserCommand('T', "erase the MQTT settings and restart",
        ResetCommandHandler);

    // Build device's serial number.
    char Sn[24];
    snprintf(Sn, 24, "DRONETALES-%llX", ESP.getEfuseMac());

    // Configure the Bridge accessory. We do not need to add name as it is taken
    // from the begin() method.
    new SpanAccessory();
    new Service::AccessoryInformation();
    new Characteristic::Identify();
    new Characteristic::Manufacturer("DroneTales");
    new Characteristic::SerialNumber(Sn);
    new Characteristic::Model("DroneTales Video Doorbell");
    new Characteristic::FirmwareRevision(FIRMWARE_VERSION);

    // Configure doorbell switch.
    new SpanAccessory();
    new Service::AccessoryInformation();
    new Characteristic::Identify();
    new Characteristic::Manufacturer("DroneTales");
    new Characteristic::SerialNumber(Sn);
    new Characteristic::Model("DroneTales Video Doorbell");
    new Characteristic::FirmwareRevision(FIRMWARE_VERSION);
    new Characteristic::Name("Video Doorbell Sound Switch");
    new DoorbellSwitch();

    // Create and start doorbell signal processing tasks. Store its result in
    // separate variable so we can decide what to do next.
    BaseType_t SignalRes = xTaskCreate(DoorbellSignalTask, "Doorbell Signal Task",
        2048, nullptr, tskIDLE_PRIORITY + 1, &DoorbellSignalTaskHandle);
    if (SignalRes != pdPASS)
        Serial.println("Failed to create Doorbell Signal Task");
    
    // Create and start doorbell MQTT processing tasks. Store its result in
    // separate variable so we can decide what to do next.
    BaseType_t MqttRes = xTaskCreate(DoorbellMqttTask, "Doorbell MQTT Task",
        4096, nullptr, tskIDLE_PRIORITY + 1, &DoorbellMqttTaskHandle);
    
    // Now if at least one task failed and OTA is pending - reboot to
    // rollback to working firmware.
    if ((SignalRes != pdPASS || MqttRes != pdPASS) && IsOtaPending())
        Reboot();

    // If at least one task started then we can attach interrupts so something
    // will work.
    if (SignalRes == pdPASS || MqttRes == pdPASS)
    {
        attachInterrupt(BELL_BUTTON_PIN, RingInterrupt, CHANGE);
        return;
    }
    
    // If no one task started simple report error state and do nothing.
    // We do not need to attach interrupt or something else.
    Serial.println("No one doorbell task was started. The doorbell is malfunction.");
}

// Arduino main loop.
void loop()
{
    // Process the HomeSpan messages.
    homeSpan.poll();
}

/**************************************************************************************/
