# Video Doorbell for Apple Home

![License: GPL v3](https://img.shields.io/badge/license-GPL--3.0-blue)
![Platform: ESP32-C3](https://img.shields.io/badge/platform-ESP32--C3-informational)
![HomeSpan: 2.x](https://img.shields.io/badge/HomeSpan-2.x-success)
![OTA: enabled](https://img.shields.io/badge/OTA-enabled-success)
![Protocol: MQTT](https://img.shields.io/badge/protocol-MQTT-informational)
![HomeBridge: camera-ui](https://img.shields.io/badge/HomeBridge-camera--ui-success)

Here you will find the firmware for a smart video doorbell compatible with Apple Home. If you have any questions, you can ask them in my [Telegram channel](https://t.me/drone_tales).

<img width="1280" height="640" alt="Video Doorbell for Apple Home" src=".github/social-preview.png" />

**Components used**

- Wireless doorbell - 1 pc.
- ESP32C3FN4 Super Mini - 1 pc.
- 5V 1A power supply - 1 pc.

**Arduino libraries used**

- esp32 by Espressif Systems (board)
- HomeSpan
- PubSubClient

**Arduino IDE settings**

- Board: ESP32C3 Dev Module
- ESP CDC On Boot: Enabled
- CPU Frequency: 80MHz (WiFi)
- Core Debug Level: None
- Erase All Flash Before Sketch Upload: Disabled
- Flash frequency: 80Mhz
- Flash Mode: QIO
- Flash Size: 4MB (32Mb)
- JTAG Adapter: Disabled
- Partition Scheme: No FS 4MB (2MB APP x2)
- Upload Speed: 921600
- Zigbee Mode: Disabled
- Programmer: Esptool

## Videos

1. [Apple Home: Cheap Chinese Cameras — Installing HomeBridge](https://youtu.be/Dx2-p7UPayY) — installing HomeBridge for the camera part of the setup.
2. [Apple Home: Building a DIY Surveillance System](https://youtu.be/r_2EdMq5mtc) — building the DIY camera surveillance system.
3. [Apple Home: A Smart Doorbell, Cheap and Cheerful](https://youtu.be/UexestUQARw) — the doorbell build: receiver modification, ESP32-C3 wiring, flashing and HomeKit setup. Russian audio, English subtitles available.
4. [Apple Home: A Video Doorbell from a Cheap Chinese Camera](https://youtu.be/CL_xYjn37BE) — the video doorbell with a cheap IP camera.
5. [Adding Sound to Apple Home Cameras](https://youtube.com/shorts/5GIIGDH4DWg) — a short about adding sound to Apple Home cameras.

## Configuring the firmware

The MQTT broker settings (address, port, user name and password) are not part of the sketch. They are entered from the HomeSpan CLI and stored in the device's non-volatile memory.

Upload the sketch, connect the device to a computer and open the Serial Monitor with the **115200** baud rate and the **Newline** line ending.

On the first power-up the device starts the HomeSpan setup access point. Connect to the `HomeSpan-Setup` Wi-Fi network (password `homespan`) and open [http://192.168.4.1](http://192.168.4.1) to enter your home Wi-Fi credentials. Unless you create your own code on that page, the HomeKit pairing code is `83278456`.

### Configuring MQTT

Type `@M` in the Serial Monitor and answer the questions:

```
@M
*** MQTT Configuration ***
Press Enter to keep the current value.

  Server IP [192.168.1.10]:
  Port [1883]:
  User name [mqttuser] (space to clear):
  Password [s3cr3t] (space to clear):

  Checking 192.168.1.10:1883... OK

  Configuration saved. Restarting...
```

- The server address must be an IPv4 address; host names are not supported.
- Press Enter to keep the current value.
- Type a single space to clear the user name or password.
- If the user name is empty, the password is cleared and not requested.
- If the settings have not changed, the device prints `Nothing changed.` and keeps running.
- If the connection check fails (the broker is unreachable or the device is not connected to Wi-Fi), the device asks `Save anyway? (y/N):` and saves the settings only when the answer is `y`.

The device restarts after the configuration is saved and applies the new settings. To erase the stored settings and disable MQTT, type `@T`.

The doorbell topic and the ring message are still set in the sketch. If you change them in HomeBridge (see below), update `MQTT_DOORBELL_TOPIC` and `MQTT_DOORBELL_MESSAGE` to match and upload the sketch again.

### OTA updates

The sketch calls `homeSpan.enableOTA()` before `homeSpan.begin()`, so the device can be updated over Wi-Fi. It appears as a network port in the Arduino IDE (*Tools → Port*).

The project uses the **No FS 4MB (2MB APP x2)** partition scheme: two application slots, so an OTA upload writes to the inactive slot while the current firmware keeps running.

1. Make sure the device is connected to the same network as the computer, then select its network port in the Arduino IDE.
2. Upload the sketch. On the first OTA upload the IDE asks for the OTA password: **`homespan-ota`**. It can be changed from the HomeSpan CLI with the `O` command, or from the sketch with `homeSpan.enableOTA("new-password")`.
3. The device reboots into the new firmware. The firmware version is reported in the serial log and in Apple Home (`FirmwareRevision`).

The first installation, and any change of the partition scheme, must be done over USB: OTA cannot rewrite the partition table.

The sketch includes `SpanRollback.h` and marks the image valid after the first HomeSpan poll: by then the sketch has started and HomeSpan has completed its initial polling pass. If a new image crashes before that point, or the doorbell tasks cannot be created, the bootloader rolls back to the previous firmware on the next reboot. Wi-Fi availability is not a criterion — a network problem does not invalidate a working firmware. HomeSpan's safe-load check also rejects an OTA image that does not enable OTA, so keep `homeSpan.enableOTA()` in every build.

Re-flashing over USB with *Erase All Flash Before Sketch Upload: Disabled* keeps the NVS partition: MQTT settings and HomeKit pairing survive. A full flash erase wipes them.

## Configuring HomeBridge

In this part you will find detailed instructions for configuring HomeBridge to work with this device.

### Configuring the MQTT broker

Connect to your HomeBridge via SSH and run the following commands:

`sudo apt-get update`  
`sudo apt-get upgrade`  
`sudo apt-get install mosquitto mosquitto-clients`  
`sudo systemctl enable mosquitto`  
`sudo nano /etc/mosquitto/mosquitto.conf`

The last command will open the MQTT broker configuration file. Completely delete all contents of this file and insert the following lines:

```
per_listener_settings true

pid_file /run/mosquitto/mosquitto.pid

persistence true
persistence_location /var/lib/mosquitto/

log_dest file /var/log/mosquitto/mosquitto.log

include_dir /etc/mosquitto/conf.d

listener 1883
allow_anonymous false
password_file /etc/mosquitto/passwd
```

Now you need to create a new user for the MQTT broker. To do this, run the following command:

`sudo mosquitto_passwd -c /etc/mosquitto/passwd mqtt_user_name`

Instead of *mqtt_user_name*, specify a new username (for example: mqttuser). Enter a new password for the newly created user when prompted.

Restart the MQTT broker with the following command:

`sudo systemctl restart mosquitto`

### Configuring HomeBridge

Connect to your HomeBridge via the web interface. Select *Edit JSON*.

In the *CameraUI* section, update the MQTT settings as shown below:

```
"mqtt": {
    "active": true,
    "tls": false,
    "host": "127.0.0.1",
    "port": 1883,
    "username": "mqtt_user_name",
    "password": "mqtt_password"
},
```

Replace *mqtt_user_name* and *mqtt_password* with the username and password of the user you just created.

Scroll down to the *Camera* section and find the *mqtt* section. Modify it as shown below. If there is no such section, add it immediately after the *videoanalysis* section.

```
"mqtt": {
      "doorbellTopic": "doorcam/bell",
      "doorbellMessage": "RING"
},
```

Now add the following line immediately after the *videoConfig* line:

`"doorbell": true,`

**Do not forget to configure the MQTT broker on the device (see [Configuring MQTT](#configuring-mqtt)).**

DONE.

## See also

- [SimpleDoorbell](https://github.com/DroneTales/SimpleDoorbell) — the chime-only variant without a camera
- [HomeSpan](https://github.com/HomeSpan/HomeSpan) — HomeKit implementation for ESP32
- [Telegram channel](https://t.me/drone_tales)
