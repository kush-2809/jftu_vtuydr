# SmartTank LoRa encrypted sensor link (v1)

## Security model

- **Identical controller and remote firmware images** can be flashed to many installations.
- **Each controller–remote pair uses a different random 256-bit key**, provisioned over trusted *physical USB Serial*, never placed into either firmware image.
- Telemetry uses **AES-256-GCM** with authentication of the full binary packet header and sensor reading.
- The controller sends an **authenticated random 128-bit session challenge**. Both peers derive a unique session AES key using HMAC-SHA-256 and the remote's unique 64-bit session identifier, reserved from NVS in blocks.
- Packets carry an incrementing 32-bit sequence number. The controller accepts only strictly newer counters from the current authenticated remote identity.
- An S3 restart or link timeout generates a new controller challenge; previously captured sensor packets cannot authenticate in the new session.
- Unpaired S3 boards reject all radio telemetry. **There is no plaintext fallback**, including after a firmware upgrade.
- The challenge packet contains no secrets; it is authenticated but not encrypted. **Sensor readings are encrypted and authenticated.**

This is USB-based high-entropy PSK provisioning, **not** over-the-air key exchange / X25519. Never copy the same USB key to multiple independent tank installations.

## Required hardware

S3 controller LoRa pins are unchanged: SCK 14, MISO 13, MOSI 15, CS 16, RST 17, DIO0 18.

Remote ESP32 DevKit V1 LoRa pins are unchanged: SCK 18, MISO 19, MOSI 23, CS 5, RST 14, DIO0 2.

AJ-SR04M mode 1 uses TRIG 27, ECHO 26, LED 4; R19 open.

**Never attach a real pump during initial encryption validation.** Use a safely isolated test load or disconnect the SSR control circuit.

## Flash both devices

Controller, from the repository root:

```powershell
pio run -e esp32-s3-devkitc-1 -t upload
```

Remote, from `remote/SmartTankRemoteSecure`:

```powershell
cd remote/SmartTankRemoteSecure
pio run -e esp32dev -t upload
```

Use the correct USB port for each command. Firmware on only one side is not compatible with the previous plaintext counterpart.

## USB-only first pairing

1. Connect the **controller S3** to a trusted computer via USB. Open Serial Monitor at **115200 baud**. Configure *Newline* (or Both NL & CR) line ending.
2. Send `PAIR STATUS`. It should report unpaired on a first install.
3. Send `PAIR NEW`. The controller prints a newly generated **64-character hexadecimal secret ONCE** and its 16-character fingerprint.
4. Without sharing the secret online, connect the **matching remote ESP32** USB Serial Monitor at 115200. Send `PAIR SET <64HEX>`, replacing the placeholder with that exact 64-character secret.
5. Send `PAIR STATUS` on each device and confirm both fingerprints match.
6. Check Configuration → **LoRa encrypted pairing** on the S3 web portal. The portal shows the fingerprint and security counters, **never the secret**.
7. The controller challenges the remote; after authentication, encrypted readings appear automatically.

Repeat the process with **a fresh `PAIR NEW` on each controller** for pair #2, pair #3, etc.

### Rotation and remote replacement

- If the old secret was securely recorded, you may set it on a replacement remote using `PAIR SET <64HEX>`.
- If it was not retained, send `PAIR NEW` on the S3 and provision the intended replacement remote with the new key. Old remotes cannot talk to that controller after rotation.
- `PAIR ERASE YES` wipes the local pairing key. On the controller, it disables all sensor telemetry until re-paired.
- Physical USB access is a trusted administrative privilege; never expose the serial console remotely.

## Recovery, diagnostics, and safety

- If the S3 says **UNPAIRED**, its water-level display shows no live reading and the pump is held OFF by the existing LoRa/sensor interlock.
- A receiver-side **authentication failure** may mean wrong key, corrupt or legacy plaintext packets, or untrusted transmitters. No such packet can update the tank level.
- A **replay drop** means a stale sequence or a remote boot identity different from the current session.
- After a remote restart, the S3 may take its existing LoRa timeout to start a fresh challenge. The pump remains OFF when telemetry is unavailable.
- In the admin portal, check **Configuration → LoRa encrypted pairing** and **LoRa & ultrasonic diagnostics**.
- If you need to reflash with a changed partition scheme, back up required configuration first. Normal reflashing without erasing NVS preserves the pairing key.
- **Keys are stored in ESP32 NVS.** This implementation does *not* itself enable flash/NVS encryption or secure boot. If your threat model includes physical attackers who can extract flash, configure ESP32 secure boot and flash encryption through a separate hardware-specific production provisioning process.
- A radio jammer can still block traffic: LoRa encryption does not prevent denial of service.

## Frame format (binary)

- Controller challenge: 36 bytes: `STC1` (4), 128-bit challenge (16), truncated HMAC-SHA-256 authentication tag (16).
- Remote data: 37 bytes: `STD1` (4), remote session identity (8), sequence number (4), AES-GCM ciphertext (5), GCM tag (16).
- The 5-byte sensor payload contains a validity byte and 32-bit signed big-endian distance in tenths of a centimetre.
- The GCM nonce uses 4 fixed direction bytes and the 8-byte representation of the per-session increasing sequence number. Session keys are diversified by challenge and a unique remote session ID; IDs are reserved in blocks of 4096 in NVS, so reboot or repeated challenges cannot reuse an ID. If NVS reservation fails, the remote refuses to transmit.
- Both radios use 433 MHz, SF7, 125 kHz bandwidth, 4/5 coding rate, sync word `0x12` and the LoRa hardware CRC.
- Secure LoRa frame and key derivation implementation is identically copied into `include/SecureLoRaCrypto.h` and `remote/SmartTankRemoteSecure/include/SecureLoRaCrypto.h`; keep both copies synchronized when modifying the protocol.

## Suggested acceptance tests

1. Boot the controller before pairing; verify *no* plaintext DIST packet is accepted, the live tank shows no data, and the pump remains OFF.
2. Provision pair A, confirm matching fingerprints, and verify the remote's water-level measurements resume.
3. Flash pair B with identical firmware but generate **a different key**; verify remote B's packets never update controller A.
4. Power-cycle each device independently and confirm it reconnects only through a fresh authenticated session; check no stale tank value appears.
5. Simulate sensor errors, LoRa loss, and packet replay; verify SSR remains OFF on invalid/unavailable sensor telemetry.
6. Rotate the key, confirm the previous remote can no longer send accepted readings, then provision the intended remote and re-test.
