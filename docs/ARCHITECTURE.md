# NanoNET architecture

## Layers

```
 apps (UI task)            resident services (own threads)
   │  bt_*, req_*             │  sock_* / tls_* / http_*
   ▼                          ▼
 req.c ── 2 workers ──► http.c ─► tls.c (mbedTLS 3.6, session cache)
                          │          │
                          ▼          ▼
                        nsock.c  (blocking sockets over lwIP raw API)
                          │
            ══════════ net thread (prio 53) ═════════════════════
                          │
                    lwIP 2.2 (NO_SYS, IPv4, DHCP, DNS)
                          │
                    bnep_lwip.c (Ethernet frames ⇄ BNEP)
                          │
                    btstack 1.8 (HCI, L2CAP, SDP, BNEP, SSP)
                          │
                    hci_nano.c (H4 over the OS Bluetooth UART)
                          │
                 iPod OS UART driver ─ BCM2076 controller
```

- Everything below `nsock` runs on one **net thread** at kernel priority 53, just below the UI task (52). The btstack run loop (`run_loop_nano.c`) drives both btstack and lwIP's timers. lwIP is built `NO_SYS`, and only the net thread touches it.
- `nsock.c` connects worker threads to the net thread. Each socket has:
  - a 64 KiB receive ring and a 16 KiB transmit ring;
  - a semaphore that the net thread posts on any progress.

  Workers block on the semaphore with timeouts. The TCP window opens only as the reader consumes data, which gives backpressure to the sender.
- `tls.c` runs mbedTLS on the calling thread, over `nsock`.
  - One CTR-DRBG and one SSL config are shared by all connections.
  - Up to 4 hosts keep a cached session for resumption.
  - A full ECDHE-RSA handshake costs 0.6–1.3 s of CPU when the iPod is idle, and several seconds while audio decodes. A resumed one costs about 0.2 s.
- `http.c` is a small HTTP/1.1 client: chunked bodies, `Content-Length`, redirects, `Range`, and `Set-Cookie` collection.
- `req.c` runs requests for apps on two worker threads at priority 54.

## Taking over Bluetooth (`hci_nano.c`)

The iPod's OS keeps owning the Bluetooth UART driver. When Bluetooth is on in Settings, that driver has already powered and patched the BCM2076 controller and set its baud rate. NanoNET swaps two function pointers in OS data (firmware 1.1.2 addresses):

- **RX.** The UART receive loop hands raw H4 bytes to a transport-ops table. NanoNET replaces the table's dispatch entry. While NanoNET holds the controller, the bytes go to its ring buffer; otherwise they go to the OS parser.
- **TX.** Every OS packet passes through one transmit hook. While NanoNET holds the controller, OS packets are dropped (and reported as sent), and NanoNET calls the original transmit function directly.

OS commands that are dropped this way get a fake Command Complete or Command Status event, so the OS stack never reaches its command timeout (on timeout it reboots the device).

**Known issue.** After the iPod leaves USB disk mode, the next app launch makes the OS re-initialise Bluetooth: it sends `HCI_Reset` and `Read_Local_Version`. NanoNET answers both with fakes, and the device freezes. Answering with a status-only Command Complete is not enough for an OS that is re-initialising the controller. The planned fix is for NanoNET to yield the controller when it sees an OS `HCI_Reset`.

The patches live in RAM only, so a reboot restores the stock firmware. `bt_stop()` hands control back. The OS stack then needs Bluetooth toggled in Settings to resync with the controller.

## Service lifetime

1. An app calls `nanonet_connect()`. If no live instance is found, the client:
   - loads `nanonet.hbapp` into an OS heap block with the NanoApps relocating loader;
   - calls `payload_entry(0, NULL)`.
2. The entry, which runs at most once per boot:
   - initialises the log ring;
   - starts the heartbeat (priority 51), the stall monitor (priority 2) and a work-level probe (priority 54);
   - fills the API table and sets `magic` last;
   - writes `/Data/NanoNet/service.loc`.

   The net thread starts only on `bt_start()`.
3. The block is never freed. When the app exits, its own image is unloaded, but NanoNET's threads keep running.
4. Later clients find the instance through `service.loc`.
   - RAM survives a reboot, so a stale copy can still have a valid header.
   - The client therefore also requires `alive_ms` to be recent in the current boot's clock.
   - The heartbeat runs above the UI task's priority, so a busy system cannot make a live service look dead.

## Threads

| Thread | Kernel prio | Stack | Role |
|---|---|---|---|
| stall monitor | 2 | 4 KiB | If the heartbeat stops for 3 s, dumps the task table to the log (diagnostics). |
| heartbeat | 51 | 8 KiB | Stamps `alive_ms` every 100 ms; logs heap usage every 30 s. |
| net | 53 | 48 KiB | btstack + lwIP; started by `bt_start()`. |
| request workers ×2 | 54 | 16 KiB | `req_*` (started on the first request). |
| work probe | 54 | 2 KiB | Logs when priority-54 work starves for 3 s or more. |

The kernel does not time-slice threads of equal priority. A CPU-bound TLS handshake on a priority-54 thread delays every other priority-54 thread until it blocks.

## Memory

- NanoNET has its own TLSF heap, separate from the heaps of apps and other services.
  - It starts with a 256 KiB pool and grows in 256 KiB steps.
  - It never takes the last 1.5 MiB of OS heap, because the OS panics when its own allocations fail.
- Each open socket uses about 80 KiB of rings.
- Each TLS connection uses about 40 KiB: a 16 KiB input record, a 4 KiB output record, and the handshake state.
- lwIP has a 64 KiB heap and 24 pbufs.
- The image itself is about 230 KiB of code and data, plus about 155 KiB of BSS.

## Files on the iPod

| Path | Written by | Content |
|---|---|---|
| `/Library/NanoNet/nanonet.hbapp` | installer | the service image |
| `/Data/NanoNet/service.loc` | service | `<api addr> <nonce>` of the running instance |
| `/Data/NanoNet/bt.tlv` | service | link keys and the last PAN peer (btstack TLV) |

## Diagnostics

- **Log.** `nano_log()` output from NanoNET, and from every client that attaches, goes to one 64 KiB ring.
  - It survives a watchdog reboot.
  - BT PAN shows it on the device.
- **HCI traffic** is logged in a compact form (`> CMD …`, `< EVT …`) by `hci_dump_nano.c`.
