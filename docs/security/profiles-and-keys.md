---
title: "Profiles, keys and the lock"
sidebar_position: 20
---

# Profiles, keys and the lock

**Document version:** Phone 37 | December 2026
**Applies to:** SimpleGo core (`components/simplego_core`), SimpleGo Phone (ESP32-P4)
**Copyright:** (C) 2026 Sascha Dämgen, IT & MORE Systems
**License:** AGPL-3.0

This document describes how SimpleGo keeps the state of a profile at rest, what opens it (nothing, a PIN or the calculator), and what the emergency calculation does. It was written before the code (Phone 15, section 3) and updated where the code changed a detail; such changes are marked "As built".

## What opens the device (Phone 37)

A fresh device has no lock: it opens by itself, and the setup does not ask about one. The user can choose one of two, never both:

| Kind | Whose it is | What it is |
|---|---|---|
| none | | The profile opens at boot. Lock now, the double tap on GO and the Dock's lock functions make the screen dark; a touch opens it again without a question. |
| PIN | the host (Settings > Privacy > Lock) | An ordinary PIN entry, 4 to 12 digits. It has nothing to do with the calculator. |
| calculator | the App Incognito, which the user gets from the Store; it is installed only once a calculation is chosen | A working calculator; the user's own calculation opens the messenger. |

Which one it is stands in the key store's header and is asked for through one function, `sg_profile_lock_kind()`, so that it can later belong to one chat profile. Activating Incognito ends the PIN; while the calculator is on, no PIN can be set. The App is active exactly while the header says "calculator".

## 1. Goals and non-goals

Goals:

1. No secret of a profile reaches flash or the SD card in the clear: identity, contacts, queues, ratchets, handshake records, the history key, vault notes, the profile's own settings.
2. One calculation opens everything (the device, the chats, the vault). Unlocking happens in a working calculator; a wrong calculation only shows its result. Nothing is counted, nothing waits, nothing is erased after wrong calculations.
3. An emergency calculation opens a second profile with its own contacts, chats and vault. Storage size, key names, file names and the time an unlock check takes do not show whether a second profile exists.
4. Locking leaves no key material and no decrypted state in RAM and stops all network traffic of the core.

Non-goals (this step):

- Protection against an attacker who can read the flash and the SD card **and** has the device secret. Today the device secret is a random value in NVS (section 4), so a flash dump allows an offline search over calculations. A 6 + 6 digit calculation has about 2 × 10^12 candidates per sign and costs one Argon2id derivation each (section 5), which makes the search long, but not impossible. The P4's HMAC peripheral with an eFuse key (a later step) removes the device secret from flash and turns every guess into an operation on this device.
- **A short PIN does not protect against somebody who reads the memory chip.** The wait after wrong entries (section 5.1) counts only on the device itself. Who has the flash contents, and with them today's device secret, tries PINs on a computer without any wait: every PIN of 4 digits is found in minutes, one of 6 digits in hours, at one Argon2id derivation each. A PIN protects against someone who holds the device and types. Against reading the chip only a long PIN or a long calculation helps, until the device secret is in an eFuse.
- Hiding the second profile from someone who holds its calculation and analyses a flash dump while the real profile is only "kept closed" (section 8.3). With "erase" nothing of the real profile is left to find.

## 2. Profiles

- Two profile slots, A and B. Each holds a complete SimpleX state (identity, contacts, queues, ratchets, handshake records, relays, home relay, profile name, PQ setting, contact slot generations), its own chat history and its own vault.
- Without an emergency calculation only slot A is in use.
- Nothing in storage names a slot "real" or "emergency". A slot is a pair of key entries in the key store (section 6); the records of both profiles live side by side under names that only the owning profile can compute (section 7).
- A profile is opened at boot (or when the calculator is unlocked) and stays open until the device is locked. There is no switch between profiles without a lock. As built: a lock restarts the device (section 9), so exactly one profile is open per boot.

Device settings are not part of a profile and stay as they are: Wi-Fi, language, brightness, time zone, transport mode (DIRECT / TOR_STRICT), the auto-lock interval, and the key store itself.

## 3. Profile master key (PMK)

- 32 random bytes per profile, from `sg_entropy_fill()`. No key exists if the entropy pool fails (fail closed, as in Phone 14).
- Keys derived from it with HKDF-SHA256 (salt empty, distinct info strings):
  - `K_name = HKDF(PMK, "simplego-profile-name-v1")`: names records and files;
  - `K_rec  = HKDF(PMK, "simplego-profile-record-v1")`: encrypts NVS records;
  - `K_file = HKDF(PMK, "simplego-profile-file-v1")`: encrypts vault notes.
- The chat history keeps its own master key (`hist_mk`, 32 random bytes, Phone 02a format v3). It is now a record of the profile, so it is encrypted under `K_rec`. Existing history files need no re-encryption.

## 4. Device secret

`sg_device_secret(in, len, out32)` is a hook of the core (`include/sg_profile.h`). It returns a 32-byte value bound to this device and to `in`:

- Today: `HMAC-SHA256(device_secret, in)`, where `device_secret` is 32 random bytes in NVS (namespace `simplego`, key `dev_s`), created once.
- Later on the P4: the HMAC peripheral with an eFuse key (`esp_hmac_calculate`), so the secret never exists in flash or RAM. The hook keeps its signature; nothing else changes.

As built: the hook takes an input instead of returning the secret, because the HMAC peripheral cannot hand its key out. Its name follows the briefing.

## 5. Unlock key (KEK)

- The calculation is normalised: digits, one sign, digits, no spaces, the sign written as `+ - * /`. Only such an expression is a candidate. Decimals, parentheses, percent or more than one sign never open anything.
- `X = Argon2id(calculation, common_salt, opslimit, memlimit)` (libsodium `crypto_pwhash`, 32 bytes). The memory comes from the heap; above the PSRAM malloc threshold it is PSRAM.
- For each key entry `i`: `KEK_i = sg_device_secret("simplego-kek-v1" || X || entry_salt_i)`.
- Argon2id runs **once** per candidate; the per-entry salts make the four KEKs independent.
- Parameters are fixed in the key store header, so they can be raised later without a format change. The values and the measured time on the P4 are in the Phone 15 report and in section 12.

### 5.1 PIN (Phone 37)

- A PIN is 4 to 12 digits. It goes the same way as a calculation: `X = Argon2id(PIN, common_salt, opslimit, memlimit)`, once per entry, then `KEK_i = sg_device_secret("simplego-pin-v1" || X || entry_salt_i)`. The key name differs from the calculation's (`simplego-kek-v1`), so the same characters never give the same key: a PIN opens nothing in the calculator, a calculation nothing in the PIN entry.
- Set twice; changed and switched off with the present one. Activating Incognito asks for the present PIN first, then for the new calculation.
- Wrong entries are counted in NVS (device key `pin_n`, plain). The count is written **before** the check, so a reset in the middle of one does not give it back, and set to 0 by the right PIN. After five wrong entries the next check waits 30 s, then 1, 2, 4 and always 5 minutes (`sg_pin_wait.h`). A restart keeps the count and starts the wait again, because no clock says how long the device was off. A count that cannot be read waits too. Nothing is ever erased.
- The calculator counts nothing and never waits, as before.

## 6. Key store

One fixed-size record, the same size in every state:

```
magic "SGK1" | version | flags | opslimit (u8) | memlimit (KiB, u32) | common_salt (16)
entry[0..3]:  salt (16) | nonce (24) | sealed (32 + 1 + 16)
```

- `sealed` is XChaCha20-Poly1305 over `PMK (32) || entry flags (1)`, key `KEK_i`, associated data `"SGK1" || i`.
- Entries 0, 1 are slot 0; entries 2, 3 are slot 1. Entry 0 or 2 is the slot's primary calculation; entry 1 or 3 is a second calculation that opens the same profile (section 8.4). An unused entry holds random bytes of the same size.
- Header flags: `CALC` (0x01), the calculator is on; `PIN` (0x02, Phone 37), the PIN is on; never both. Size and layout are the same as before, and a store of older firmware is read as it is. An older firmware does not know `PIN`: it finds no entry that opens and stops at the start, nothing is lost. Without both flags, the primary entry of the profile that switched it off (entry 0 or 2) is sealed under `KEK_i = sg_device_secret("simplego-nocalc-v1" || salt_i)` and opens at boot without a calculation; boot tries both primary entries.
- Entry flag `ERASE_OTHER`: opening this entry destroys the other slot (section 8.2).
- Where it lives: on the P4 the raw partition `sg_keys` (two 4 KB sectors with a sequence number: a new copy is written to the free sector, then the old sector is erased, so an overwritten slot is physically gone and a power cut leaves one valid copy). Without that partition (T-Deck) an NVS blob `ks` in namespace `simplego`; the T-Deck never rewraps (it has no calculator), so NVS keeping old copies until garbage collection does not matter there.

### Unlock check

On "=" with a candidate: derive `X` once, compute all four KEKs, try all four entries, always all four, in the same order. A successful open yields a PMK and the entry flags; the check runs in a background task, and only the latest candidate is checked. The calculator shows the result at once and never waits for the check. The time of a check does not depend on which entry matched, or whether any did (measured, section 12).

## 7. Encrypted records

`smp_storage_save_blob()`, `_load_blob()`, `_delete()`, `_exists()` and `_save_blob_sync()` keep their signatures. Behind them:

- Device keys (`tr_mode`, `tz_offset`, `dev_s`, `ks`) stay plain in namespace `simplego`.
- Every other key is a profile record: stored in namespace `sg_rec` under `"r" + hex(HMAC-SHA256(K_name, logical name))[0..14]` (15 characters), value `nonce (24) || XChaCha20-Poly1305(K_rec, nonce, data, ad = stored name)`.
  - The stored name binds the record to its place; it is derived from the logical name with a key, so this is equivalent to binding the logical name, and it lets a profile recognise its own records without knowing their logical names (section 8.2).
  - A fresh random nonce for every write.
- The direct NVS accesses of the core (`smp_contacts.c`, `reply_queue.c`, `smp_history.c`) now go through these functions.
- Without an open profile, every profile record operation fails (`ESP_ERR_INVALID_STATE`).

### Files on the SD card

- Chat history and vault notes of every profile are in one directory, `/sdcard/simplego/data/`, under 8.3 names `hex(HMAC-SHA256(K_name, logical name))[0..8]` with the extension of the logical name (`.bin`, `.old`, `.tmp`).
- As built: the briefing asks for "the profile's own directory whose name does not reveal the profile". Two directories would show that two profiles exist, so both profiles share one directory and each file name is keyed. The FAT volume has no long file names (8.3), so a name carries 32 bits of the hash; the logical names per profile are few (3 per contact slot plus the notes), so a collision is unlikely and is detected (the record does not decrypt).
- History files keep their format (header, AES-256-GCM records under keys from `hist_mk`). Vault notes are `nonce (24) || XChaCha20-Poly1305(K_file, nonce, note, ad = file name)`.
- Received files and the Vault's files are in the same directory, each one a stream of 4 KB blocks (XChaCha20-Poly1305) under a key of its own, derived from the PMK and the file's random id.
- Deleting such a file (Phone 34) overwrites its first block with random bytes, waits until the card has them, and removes the file. The first block holds the stream's random header; the stream's key is derived from it and it is part of every nonce, so the blocks that stay behind cannot be decrypted, not even with the profile's key. Overwriting has a limit: an SD card writes to new cells and may keep an old copy of any block, the first one included. Against someone who reads the card's chips, a deleted file is protected by the encryption, not by the overwriting. The index says that a file goes before the file is touched, so a power cut leaves it whole and listed, or gone after the next unlock.

## 8. Calculator, emergency calculation, erase

### 8.1 Switching the calculator or the PIN on and off

- On (activating the App Incognito): the new calculation is chosen and confirmed; the open profile's primary entry is resealed under its KEK (new entry salt and nonce) and the header gets `CALC` (and loses `PIN`). Every other entry stays as it is. The common salt and the Argon2id parameters are set once, when the key store is created, and never change: new ones would invalidate the other slot's entries, which were derived under them, and the open profile cannot know whether the other slot holds anything (section 8.4). A key store made before a change of the parameters keeps its own.
- Off (deactivating or removing Incognito, after the current calculation): the open profile's primary entry is resealed under the device-only KEK and `CALC` is cleared. If the profile has an emergency calculation, a confirmation asks whether its slot is kept (it opens again once the calculator is on) or erased.

- PIN on, changed, off: the same steps with the PIN's key and the flag `PIN`. An emergency profile that was kept stays kept; a PIN cannot open it.
- A change is one write of the whole store to the free sector, then the old sector is erased. A power cut at any point leaves the old or the new lock, never neither (host test `test_profile`).

### 8.2 Emergency calculation

Set from inside a profile (the settings of the App Incognito):

1. A calculation different from the profile's own is chosen and confirmed. It must not open any entry (that would be the profile's own or an existing second calculation).
2. A new PMK is drawn for the other slot. Its primary entry is sealed under the emergency calculation with the entry flag `ERASE_OTHER` if the mode is "erase"; its second entry is random.
3. The new profile receives two records: the profile name of the current profile, so it looks the same, and a mark that it has not been used yet (removed at its first opening; the device then knows that no App is installed in it).
4. The current profile stores, in its own (encrypted) record `emg`, the slot index, the emergency entry's KEK and salt and the mode, so it can change the mode later without the calculation.

When the emergency calculation is entered:

- "Keep closed": the second profile opens like the first would. The real profile stays sealed; its queues are not subscribed, its messages wait on the relays.
- "Erase": before the profile is loaded, the other slot's two entries are replaced by random bytes in the key store (physically, section 6), and the opened entry's `ERASE_OTHER` flag is cleared. Then the opened profile loads as usual. A background task removes every record in `sg_rec` that does not decrypt under the opened profile's `K_rec` (they belonged to the erased profile and can no longer be decrypted by anyone), and overwrites with random bytes and removes every file in `data/` that is not one of the opened profile's names. The key store keeps its size and layout: an unused slot of random bytes looks like any other. Nothing about the erase is logged in a release build (the cleanup's counts are logged in test builds only), so someone watching the serial console while the emergency calculation is entered sees the same lines as for any unlock.

### 8.3 What stays visible

- Without keys: the key store (fixed size, always four entries), `sg_rec` with records under keyed names, `data/` with files under keyed names. The number of records and files grows with use; it does not say how many profiles made them.
- With the second profile's calculation, someone can compute which records and files are the second profile's. With "keep closed" the rest is visibly someone else's: that is a limit of "keep closed", not of "erase".

### 8.4 Inside the second profile

The settings show "Emergency calculation: Not set", as in any profile without one. Setting one there must not touch the other slot (it may hold the real profile, which the second profile cannot know). As built: it uses the second entry of the profile's own slot: the new calculation opens the same profile. The mode ("keep closed" or "erase") is stored and shown but has no effect there: the second profile has no other profile of its own to keep closed or erase. This needs no extra storage, so nothing changes size.

### 8.5 Changing the calculation

The open profile's primary entry is resealed under the new calculation (new entry salt and nonce). The other slot is untouched.

## 9. Locked state

- Lock now, auto-lock (1, 5 or 15 minutes without touch), a double tap on GO and every boot lead to the calculator. Lock now and the double tap lock at once.
- As built (Phone 15b, 15c): the P4 locks without a restart. The calculator replaces the open page at once, without motion: any transition that runs ends, the pages are hidden and the calculator is drawn in the same refresh (Phone 15c; Phone 15b pushed the page away). Then, behind the calculator, the device takes the open profile apart in place:
  0. The core is told to stop. From here every deletion ends before its next file (Phone 34): a folder, a selection, removing the Vault App, disappearing messages. What it did not reach is still there, encrypted and listed; a Vault that was being removed is installed and off after the unlock, and Remove finishes the rest.
  1. The UI stops taking core events, the pages, toasts and image caches are freed (the snapshots of open pages zeroed first) and all three frame buffers are drawn again with the calculator only.
  2. Wi-Fi stops: no association, no relay connection.
  3. The core stops its tasks and resets (`simplego_core_reset`): every heap block it allocated goes through the tracked allocator `components/sg_mem` and is zeroed and freed, and all of its static state (`.data` and `.bss` of the core, sntrup761, wolfSSL and zstd) is put back to its initial values from ranges the linker gives it (`components/sg_mem/linker.lf`). `tools/check_core_alloc.py` proves both on every build: no object of those archives calls a heap function past `sg_mem` (one listed exception: DNS lookup contexts, zeroed when freed), and every static section lies in a reset range.
  4. The unused part of each remaining task stack is overwritten, then all free heap (internal RAM and PSRAM) is zeroed, as at boot. The free blocks are cleared in place while the heap's lock is held, in passes of at most 64 KB and 200 µs, so the panel's frame interrupt is never held up (Phone 15c: one pass over a 20 MB block held it for 85 ms and the DSI bridge showed its fill colour, blue, for five frames).
  5. The core starts again, the key store is read: the profile is locked, the calculator takes the next calculation.
  If any step fails, the device restarts instead (fail closed); the boot (section 10) then gives the same result.
- Libraries outside the core that see plain data (cJSON through the core's allocator hooks, libsodium, lwIP, the SD card's FILE and FATFS buffers) free their blocks before the reset or hold only ciphertext; whatever they freed is zeroed by step 4.
- Test builds keep a copy of the PMK and of one record key in RTC memory so the RAM scan can look for them; release builds have no such copies.
- While locked the core holds no profile: no Wi-Fi association, no DNS, no relay connection, no SNTP, no notification.
- Unlock loads the profile (contacts, chats, history, vault) and then starts Wi-Fi and the relay connection; the chats are visible before the connection exists (Phone 15, section 1). The contacts and the chat summaries are read before the chat list is built (Phone 15c), so the list is complete on its first frame. The calculator pushes away to the left under the incoming chats.
- Phone 37: with a PIN the same steps run behind the PIN entry. Without a PIN and without the calculator they run behind the dark screen; the profile stays closed until a touch, then its entry opens under the device-only KEK. Such a lock wipes the keys from RAM, but it asks nothing.
- Unlocking the calculator plays the opening animation, a PIN only gives way. Nothing moves on the way into a lock.

## 10. Boot

1. Overwrite all free internal RAM and PSRAM with zeros (P4).
2. Read the key store header. With `CALC` or `PIN`: no boot screen; the calculator or the PIN entry is shown as soon as the display is up.
3. Without a key store: first start or migration (section 11), slot A is created without protection, then setup runs.
4. Without both: the primary entry sealed under the device-only KEK opens at once.
5. With one of them: the matching entry opens its profile; an `ERASE_OTHER` flag acts before the profile loads.

A lock in place (section 9) ends in the same state as step 5, without a restart.

## 11. Migration

Once, when no key store exists and the core's plaintext state does:

1. Slot A is created without protection (new PMK, its primary entry device-only, the three other entries random). As built: the first profile goes into slot 0 or slot 1 at random (entry 0 or 2), so a slot's position says nothing about which profile it holds.
2. Every blob in namespace `simplego` except the device keys is read, written as a record of A, read back and compared, and only then erased in plain.
3. `hist_mk` moves the same way (it is one of those blobs). History files `msgs/chat_XX.{bin,old,tmp}` are renamed to their keyed names in `data/`.
4. A device with a key store is never migrated again. A device without a calculator stays without protection.

NVS erases an entry by marking it; its bytes stay in the flash page until NVS reuses the page. The plaintext copies left by the migration are therefore not physically gone at once (see the report).

## 12. Parameters and measurements

Measured on the P4 (ESP32-P4 rev 3.2, Argon2id memory in PSRAM), Phone 15 test build.

**Argon2id.** The time grows with passes times memory, about 55 µs per KiB and pass:

| opslimit | memlimit | time |
|---|---|---|
| 3 | 8 MiB | 1420 ms |
| 2 | 8 MiB | 935 ms |
| 1 | 16 MiB | 906 ms |
| **1** | **9 MiB** | **about 510 ms (chosen)** |
| 1 | 8 MiB | 451 ms |
| 2 | 4 MiB | 466 ms |
| 1 | 4 MiB | 225 ms |

Chosen: `opslimit 1`, `memlimit 9216 KiB` (`KS_OPSLIMIT`, `KS_MEMLIMIT_KIB` in `sg_profile.c`). At equal time, memory raises the cost of a guess on other hardware more than passes do; RFC 9106 allows one pass. 9 MiB is what the P4's PSRAM gives in half a second.

**Unlock check** (one Argon2id, four KEKs, four entries; `ks time 50`, while locked, median of 50 runs):

| key store | normal | emergency | second calculation of B | no match |
|---|---|---|---|---|
| one profile | 507.79 ms | n/a | n/a | 507.75 ms |
| with an emergency profile | 508.39 ms | 508.29 ms | n/a | 508.44 ms |
| same, after a restart | | | | 507.75 ms |
| emergency profile with its own second calculation | 508.38 ms | 508.31 ms | 508.53 ms | 508.47 ms |

Within one boot the cases differ by at most 0.22 ms, between boots the same case differs by up to 0.7 ms: the result does not show whether an entry matched. The spread of one series (min to max) is 0.3 to 0.6 ms. Unlocking from the calculator takes 509 to 512 ms (the check, then the profile opens).

**Sizes.** Key store: 420 bytes in every state (header 28 bytes, four entries of 89 bytes, then a sequence number and a SHA-256 over both). A record: its data plus 40 bytes (nonce 24, tag 16). Setting an emergency calculation adds three records (the profile's `emg` record, the new profile's name and its mark "not used yet", which goes at its first opening), under keyed names like every other.

**Boot.** Free RAM zeroed at start: 28.6 MB in 122 ms. With the calculator on, it is on the screen 1.23 s after the reset (Phone 15: 1.84 s); the backlight comes on with that first frame. With the calculator off, the boot screen is the first frame, 1.13 to 1.15 s after the reset.

**Lock in place, Phone 15c** (test build, calculator on, 84 locks in one boot: GO double taps on the chats, while the menu opens, while it closes and while the chat rows come in; Lock now; the lock line during the menu's opening and during the rows): the calculator is on the panel 16 to 39 ms after the trigger (drawn and handed over 13 to 28 ms after it), no frame of the panel starts late (counted from 16.9 ms, a frame takes 16.54 ms). Taking the profile apart then takes 323 to 404 ms behind the calculator, zeroing 24.9 MB of free RAM about 207 ms of that. After every lock a scan of all RAM finds neither the PMK nor a record key. Internal RAM free after a lock: 161 KB every time, lowest ever 141 KB. Cold boot to the calculator: 1.14 to 1.22 s. Unlock: the push starts 650 to 686 ms after the calculation was typed (the check about 520 ms, the contacts 76 ms), the chats are in after 1.26 to 1.30 s.

**Lock in place, Phone 15b** (test build, calculator on, 50 locks in a row): the first frame of the lock's push is on the panel 17 to 21 ms after the trigger (the copy of the shown frame about 7 ms, composing the first frame about 10 ms), the push runs at 61 to 64 fps, and the calculator is in 579 to 595 ms after the trigger. Taking the profile apart then takes 190 to 245 ms behind the calculator: the UI and the core 97 to 115 ms, zeroing 12 to 24 MB of free RAM 58 to 109 ms, the core again 34 to 35 ms. After a lock a scan of all RAM (28.7 MB) finds neither the PMK nor a record key; the network counters stay at 0 while locked. Internal RAM free after a lock stays at 157 KB over 50 cycles (lowest ever 138 KB).
