# PS5 ESP32 Remote

Wake a PS5 and press keys on it from your phone, using one ESP32 and a Telegram bot. It works from a **fully powered-off** console, so you can recover remotely after a power cut and then connect with Remote Play.

```
/wake                    power on the PS5 (also from a full shutdown)
/status                  PS5: awake / rest mode / off, and whether the keyboard is connected
/key enter enter         press keys (names, combos)
/type 1234               type text, such as your PS5 passcode
```

![Architecture](docs/architecture.svg)

## How it works

- **Wake:** a PS5 wakes when a controller it has paired with contacts it over Bluetooth. The ESP32 copies your DualSense's Bluetooth address and contacts the PS5 as that controller. No pairing is needed for this, only the two addresses.
- **Keys:** the same ESP32 also pairs with the PS5 as an ordinary Bluetooth keyboard.
- **Control:** the board joins your Wi-Fi and polls a private Telegram bot. It makes only outgoing connections, so your router needs no port forwarding. Only your own Telegram chat is obeyed.
- **Status:** the board asks the PS5 for its state with Remote Play's discovery message on your LAN.

The ESP32 can only have one Bluetooth address per boot, so it has two modes:

![Boot modes](docs/modes.svg)

`/wake` reboots the board into WAKE mode for one boot, then back to KBD mode. After `/wake`, the keyboard takes about 30 seconds to reconnect.

## What you need

| | |
|---|---|
| ESP32 board | The **original ESP32** (for example an ESP32-WROOM-32 DevKit). Other chips such as S3 and C3 have no Bluetooth Classic and will not work. |
| USB cable and a USB power source | Any 5 V USB charger or port that stays on, near the PS5 (see step 8). |
| A DualSense | Already paired with your PS5. |
| Wi-Fi | 2.4 GHz. A dual-band network with one name is fine. |
| Telegram | An account, and a bot you create below. |
| Computer | macOS, Linux or Windows with ESP-IDF 5.5 and Python 3. |

Tested on one PS5 and one ESP32-D0WD-V3 board with ESP-IDF 5.5. Other setups may need small changes.

## Setup

### 1. Get your DualSense's Bluetooth address

You need the address of a controller that is already paired with your PS5.

**Easiest, any OS, nothing gets paired with your computer:** plug the DualSense into your computer with a USB data cable, then run:

```bash
uv run --with hidapi tools/dualsense_mac.py
# or: pip install hidapi && python3 tools/dualsense_mac.py
```

It prints something like `DualSense: AA:BB:CC:DD:EE:FF`. If it finds nothing, try another cable: charge-only cables carry no data.

> **Do not pair the controller with your computer over Bluetooth to read its address.** A DualSense remembers only one host. Pairing it with a computer replaces the PS5 pairing, and the PS5 then no longer recognises it. The USB method above does not pair anything and is the safe way.

If you did pair it by accident, fix it like this:

1. Reset the controller: with it off, press the small hole on the back with a pin for a few seconds.
2. Connect it to the PS5 with a USB cable and press the **PS** button. This pairs it with the PS5 again.
3. Remove the controller from your computer's Bluetooth list, so it does not connect there instead.
4. The controller's address stays the same, so your `DS_MAC` value is still correct.

**No second controller?** Plug a normal USB keyboard into the PS5 and use it to move around the menus, then pair the controller again from the PS5's Bluetooth accessories menu. This is also how you can pair the ESP32 as a keyboard (step 6) when you have no working controller. If the ESP32 is already paired as a keyboard, you can use it instead with `/key` from Telegram. Keyboard navigation has not been tested on every PS5 screen.

### 2. Get your PS5's Bluetooth address

1. On the PS5 open **Settings → System → System Software → Console Information** and note the Wi-Fi MAC address. Menu names differ a little between versions.
2. The Bluetooth address is a neighbour of it. On the console this was tested on, it was the **Wi-Fi MAC plus 1** (for example `11:22:33:44:55:66` gives `11:22:33:44:55:67`). Try that first.
3. If `/wake` later reports no answer, try the Wi-Fi MAC plus 2, minus 1, or the same steps from the LAN MAC. Change `PS5_MAC` in `config.env`, rebuild, and flash again.

To check that the PS5 is reachable on your network and see its state (awake, rest mode), run this on the same Wi-Fi. A fully powered-off console stays silent:

```bash
python3 tools/find_ps5.py
```

That tool shows the PS5's IP and name. Its host id is not the Bluetooth address.

### 3. Create the Telegram bot

1. In Telegram search for **@BotFather**. Check the blue verified tick, then press **Start**.
2. Send `/newbot`. Give it a display name, then a username that ends in `bot` (for example `my_ps5_wake_bot`).
3. BotFather replies with **"Use this token to access the HTTP API"** followed by a string made of digits, a colon and letters or digits. That is your `TG_TOKEN`. Keep it private. If it leaks, send `/revoke` to BotFather to replace it.
4. Open your new bot (BotFather gives you a `t.me/...` link), press **Start**, and send any message.
5. Get your chat id. In a browser open `https://api.telegram.org/bot<TOKEN>/getUpdates` with your real token, and find `"chat":{"id":123456789`. That number is `TG_CHAT_ID`. Do this on your own computer, because the URL contains your token.

Use a **dedicated bot** for this project. Two programs polling one bot steal each other's messages.

### 4. Install ESP-IDF 5.5

Follow Espressif's guide: <https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32/get-started/>. Afterwards, in every new terminal:

```bash
. $HOME/esp/esp-idf/export.sh      # path of your install
```

### 5. Configure, build and flash

```bash
git clone <this repo> && cd ps5-esp32-remote
cp config.example.env config.env   # edit it: Wi-Fi, bot token, chat id, the two addresses
python3 gen_config.py              # checks the values and writes main/config.h
idf.py set-target esp32
idf.py build
idf.py -p <port> flash monitor
```

`<port>` is `/dev/cu.usbserial-XXXX` on macOS, `/dev/ttyUSB0` on Linux, `COM3` on Windows. If flashing cannot connect, hold the board's **BOOT** button while it starts. Opening the serial monitor resets the board.

`config.env` and `main/config.h` hold your secrets and are git-ignored. `gen_config.py` refuses to build with the demo values still in place.

The log should show `got ip`. Then send `/status` to your bot. You should get a reply.

### 6. Pair the ESP32 as a wireless keyboard

You need a controller for this step, because the PS5 menus need an input device the first time.

1. Power the board, with the new firmware running in KBD mode (the default).
2. On the PS5 open **Settings → Accessories → Bluetooth Accessories**. The exact menu path varies by system software version.
3. The PS5 scans and lists **Wireless Keyboard**. Select it.
4. In Telegram send `/status`. It should show `Keyboard connected to PS5`.

From now on the board reconnects by itself, about 25 seconds after it boots. The pairing is stored in the board's flash. To start over, forget the keyboard on the PS5 and run `idf.py erase-flash`, then flash again.

### 7. Test the wake

1. On the PS5, **fully** power it off: **PS button → Power → Turn Off PS5**. Do not use Rest Mode. Leave the power cable plugged in.
2. In Telegram send `/wake`.
3. Wait about a minute, then send `/status` until it shows `PS5: awake` and `Keyboard connected to PS5`.

If the real DualSense drops its connection while you test, press its PS button to reconnect it. Both use the same address, so switch the real one off while testing the wake.

### 8. Put it in place

Move the board within a few metres of the PS5 and give it permanent USB power. Any 5 V source works; the router is only one convenient choice.

| Power source | Notes |
|---|---|
| **Any USB charger** near the PS5 | Simple and always works. |
| **The router's USB port** | Works well if the router is near the PS5. The board restarts with the router after a power cut and then waits for Wi-Fi by itself. |
| **A PS5 USB port** | Only works while the PS5 is in **Rest Mode**, with **Settings → System → Power Saving → Features Available in Rest Mode → Supply Power to USB Ports** set to **Always**. A full shutdown or a power cut stops USB power on a PS5 ([PlayStation support](https://www.playstation.com/support/hardware/power-saving/)). The board would then be off at the moment you need it to wake the console, so this is **not recommended**. This author has not tested it. |

Do not power the board from a source that turns off together with the PS5.

## Using it

| Command | What it does |
|---|---|
| `/wake` | Reboots into WAKE mode, wakes the PS5, returns to KBD mode. |
| `/status` | `PS5: awake`, `rest mode (standby)` or `off or unreachable`; Wi-Fi strength; uptime; keyboard state. |
| `/key <keys>` | Presses key names or combos, separated by spaces. |
| `/type <text>` | Types text exactly, including capitals and symbols (US layout), up to 200 characters. |

`/key` names: `enter` `esc` `backspace` `tab` `space` `up` `down` `left` `right` `home` `end` `pageup` `pagedown` `insert` `delete` `capslock` `f1` to `f12`, the numpad (`kp0` to `kp9`, `kpenter`, `kpplus`, `kpminus`, `kpmul`, `kpdiv`, `kpdot`) and single characters. Combine with modifiers using `+`: `ctrl`, `shift`, `alt`, `gui`, for example `/key ctrl+a down down enter`.

Use `/type` for text and digits, and `/key` only for key names. `/key 1234` is not valid.

### After a power cut

1. Power returns. The router and board restart by themselves (the board needs a power source that comes back too, see step 8).
2. `/wake`, then wait about a minute.
3. `/status` until it shows the PS5 awake and the keyboard connected.
4. `/key enter` clears the "PS5 didn't shut down properly" screen.
5. `/key enter` selects your user, then `/type <passcode>`.
6. Connect with Remote Play.

The PS5's own login passcode is still asked for even with auto-login on, so the passcode is typed by hand and is never stored in this firmware.

## Troubleshooting

| Symptom | Likely cause and fix |
|---|---|
| No reply from the bot | Wrong `TG_TOKEN` or `TG_CHAT_ID`, or the board is not on 2.4 GHz Wi-Fi. Check the serial log. Send a message to the bot first (step 3.4). |
| "Keyboard is not connected" | Right after `/wake` the board needs about 30 seconds. Check `/status`, then retry. If it never connects, redo step 6. |
| `/wake` does nothing | `PS5_MAC` or `DS_MAC` is wrong (step 2). Try the neighbouring PS5 addresses. Make sure the DualSense is paired to this PS5, and the board is within a few metres. |
| `/key` says "some names unknown" | The key name is not in the list above. Use `/type` for text and digits. |
| The "PS5 answered the wake" message is missing | The message is not always sent. The wake still works. Use `/status` to confirm. |
| Real controller keeps disconnecting | It shares the address with the board in WAKE mode. Press its PS button to reconnect. |
| Keys arrive but the PS5 ignores them | Pair the keyboard again (step 6). Check you are on a screen that accepts a keyboard. |

## Security

- The bot token and Wi-Fi password are compiled into the firmware on the board. Anyone who holds the board or a flash dump can read them.
- Only messages from `TG_CHAT_ID` are obeyed. Other chats are ignored.
- Change the default login of your router if it still has one.
- Never commit `config.env` or `main/config.h`. They are git-ignored.

## Limits

- Needs Wi-Fi, so if the router has no internet the bot cannot be reached. The board recovers by itself when the network returns.
- Which screen the PS5 shows cannot be detected over the network. A camera would be needed for that.
- The PS5 Bluetooth address rule in step 2 was verified on one console only.

## Not affiliated

This is an independent hobby project and is not affiliated with Sony. It copies the Bluetooth address of a controller you own, so it should be used only with your own console and controller.

Related projects: [blow05/esp32_ps_wake](https://github.com/blow05/esp32_ps_wake) and [FreeTHX/wakepsx-on-bt](https://github.com/FreeTHX/wakepsx-on-bt).

## License

MIT, see `LICENSE`. `main/esp_hid_gap.c`, `main/esp_hid_gap.h` and `main/Kconfig.projbuild` come from Espressif's ESP-IDF HID device example (Unlicense or CC0).
