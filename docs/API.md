# NanoNET API reference

Everything a client needs is in [`include/nanonet.h`](../include/nanonet.h). This page explains how to use it.

## Getting the API

```c
#include "nanonet_client.h"          /* includes nanonet.h */

const char *err = NULL;
nanonet_api_t *net = nanonet_connect(&err);
```

`nanonet_connect` reads `/Data/NanoNet/service.loc` and validates the instance it points to. A valid instance has the right `magic`, `self` and `nonce`, and a heartbeat less than 1.5 s old in the current boot. If none is running, it loads `/Library/NanoNet/nanonet.hbapp` with the NanoApps relocating loader and calls its entry. Call it from the UI task.

Errors are short English strings, for example `"NanoNET missing: /Library/NanoNet/nanonet.hbapp"` or `"NanoNET service is older than this app; ..."`.

`nanonet_find()` only returns an instance that is already running; it never loads one.

A **resident service** cannot use the loader (it is app-only). The app that loads your service should pass it the `nanonet_api_t *`; NanoNCM does it this way.

### Versioning

- `NANONET_VERSION` is the version your code was built against. The service reports its own version in `api->version` and `sizeof(nanonet_api_t)` in `api->size`.
- The table only grows, so `nanonet_connect` accepts any service with `version >= NANONET_VERSION`.
- When you call an entry that was added in a later version than the one you require, check `api->version` first.

| Version | Added |
|---|---|
| 1-2 | internal, monolithic predecessor (not public) |
| 3 | first public API: Bluetooth control, `req_*`, `sock_*`, `tls_*`, `http_*`, `fs_lock`, `mem_free`, `random`, `strerror` |

## Calling rules

| Group | Blocking? | Call from |
|---|---|---|
| `bt_*`, `req_*`, `heap_stats`, `strerror` | never | anywhere, including the LVGL UI task |
| `net_resolve`, `sock_*`, `tls_*`, `http_*` | yes, bounded by the timeouts you pass | your own worker threads, **in code that stays loaded** |

- An app's image is unloaded when the user leaves the app. If your app runs a thread that is still inside a NanoNET call at that moment, the device crashes. Apps should therefore use `req_*`. The stream API is for resident services, the way NanoNCM streams music.
- Memory that NanoNET returns comes from NanoNET's heap; currently that is only the result of `http_read_all`. Release it with `net->mem_free(p)`, never with your own `free()`.
- Thread priorities are kernel numbers, and lower means more urgent. The UI task runs at 52. Run your network workers at 54 (`NANO_PRIO_WORK`) or lower priority, so a long TLS handshake cannot freeze the UI. The kernel does not time-slice between threads of the same priority.

## Bluetooth / PAN

```c
nn_bt_status_t st;
net->bt_get_status(&st);
if (st.state == NN_BT_ONLINE) { /* st.ip, st.gw, st.dns are in network byte order */ }
```

| Call | Effect |
|---|---|
| `bt_start()` | Takes the controller over from the OS stack. Bluetooth must be on in Settings; otherwise the state becomes `NN_BT_ERROR` with a hint in `message`. |
| `bt_auto_connect()` | `bt_start()`, then connects to the last peer that reached `ONLINE`. The usual call for apps. |
| `bt_scan(seconds)` | Runs an inquiry; results appear in `bt_get_devices`, with names filled in as they arrive. |
| `bt_connect(addr)` | Pairs if needed (SSP numeric comparison is auto-accepted on the iPod side), looks up NAP over SDP, opens BNEP, then runs DHCP. |
| `bt_disconnect()` | Drops the link. |
| `bt_forget(addr)` | Deletes the stored link key. |
| `bt_stop()` | Hands the controller back. Toggle Bluetooth in Settings afterwards so the OS stack resyncs. |

`state` goes through `OFF → STARTING → READY → CONNECTING → CONNECTED → ONLINE`. `link_gen` goes up by one each time the link comes online or drops. Poll it to notice reconnects without callbacks: a callback into an app could outlive the app's code.

Pairing data is kept in `/Data/NanoNet/bt.tlv`, and the last peer is remembered there too.

## Async HTTP(S) requests (`req_*`)

```c
nn_http_opts_t o = { .timeout_ms = 10000, .max_body = 64 * 1024 };
int id = net->req_http("POST", "https://api.example.com/v1/x",
                       "Content-Type: application/json\r\n",   /* extra headers, each ending in CRLF */
                       body, body_len, &o);
/* id > 0, or NN_ERR_URL / NN_ERR_BUSY / NN_ERR_NOMEM */

const char *resp; uint32_t len; int status;
switch (net->req_poll(id, &resp, &len, &status)) {
case NN_REQ_PENDING: break;                        /* poll again next frame */
case NN_REQ_DONE:    use(resp, len, status); net->req_free(id); break;   /* status = HTTP code */
case NN_REQ_FAILED:  show(net->strerror(status)); net->req_free(id); break; /* status = NN_ERR_* */
case NN_REQ_FREE:    break;                        /* unknown id */
}
```

- **Copies.** `method`, `url`, `headers` and `body` are copied, so you may free them right after the call.
- **Default headers.** `Host`, `User-Agent` (unless you pass one), `Accept: */*`, `Connection: close`, `Content-Length` when there is a body, and `Range` when `opts.range_start` is set.
- **Body size.** The response body is NUL-terminated and stays valid until `req_free`. The default cap is 256 KiB and the maximum is 4 MiB. A larger body fails with `NN_ERR_TOOBIG`.
- **Redirects.** 301/302/303/307/308 are followed, up to 5 hops, unless `opts.no_redirect` is set. 303, and 301/302 on non-GET methods, switch to GET.
- **Cancelling.** `req_free` on a pending request cancels it. It stops within about 250 ms once the request is waiting for data. DNS and TCP connect still run to their timeout.
- **Unclaimed results.** Finished results that nobody frees are dropped after 2 minutes, for example when the app exited first. Each poll restarts that timer.
- **Limits.** There are 16 slots shared by all clients, and two workers run requests concurrently.
- **Clock.** The first response with a `Date` header sets the iPod's clock.

## Stream API (resident code only)

```c
int err;
nn_http_opts_t o = { .timeout_ms = 15000, .range_start = resume_at };
nn_http_t *h = net->http_open("GET", url, NULL, NULL, 0, &o, &err);
if (!h) fail(net->strerror(err));
if (h->status == 206 || h->status == 200) {
    uint8_t buf[16384];
    int r;
    while ((r = net->http_read(h, buf, sizeof buf)) > 0) consume(buf, r);
    /* r == 0: end of body; r < 0: NN_ERR_* */
}
net->http_close(h);
```

- **`nn_http_t` fields.** `status`, `content_length` (-1 if unknown), `total_length` (taken from `Content-Range` when present), `content_type`, `set_cookie` (every `Set-Cookie` joined by `\n`, owned by the handle) and `location`. The struct continues with private state, so only ever use the pointer you were given.
- **Aborting.** `http_abort(h)`, `sock_abort(s)` and `tls_abort(t)` may be called from any thread. They wake a blocked reader with `NN_ERR_ABORTED`; you still have to call `*_close`.
- **TCP sockets.** `sock_connect` resolves the host and connects. `sock_send` sends everything or returns an error. `sock_recv` returns as soon as some data is available.
- **TLS.** `tls_connect` adds a TLS 1.2 client on top, with SNI and a per-host session cache. A resumed handshake costs about 0.2 s instead of 0.6–1.3 s of CPU. **The server certificate is not verified.**
- **Sockets.** At most 6 are open at once, across all clients. Each has a 64 KiB receive ring; the TCP window opens only as you read, so slow readers throttle the sender.

## Other entries

| Entry | Use |
|---|---|
| `log` | The shared 64 KiB log ring. `nano_log_attach(net->log)` sends your `nano_log()` output there. BT PAN shows it on the device. |
| `fs_lock()` | The OS file API is not reentrant. Resident code that does file I/O from its own threads should hold this mutex around each call, as NanoNET does for `bt.tlv`. |
| `heap_stats()` | NanoNET's malloc usage and the OS heap's free / largest block. |
| `random(out, len)` | Bytes from NanoNET's CTR-DRBG. |
| `strerror(err)` | Short English text for an `NN_ERR_*` value. |

## Error codes

| Code | Name | Meaning |
|---|---|---|
| -1 | `NN_ERR_GENERIC` | unspecified |
| -2 | `NN_ERR_TIMEOUT` | no progress within the timeout |
| -3 | `NN_ERR_CLOSED` | peer closed the connection |
| -4 | `NN_ERR_RESET` | connection reset or protocol error |
| -5 | `NN_ERR_DNS` | name lookup failed |
| -6 | `NN_ERR_CONNECT` | TCP connect or TLS handshake failed, or too many redirects |
| -7 | `NN_ERR_NOMEM` | out of memory or no free socket |
| -8 | `NN_ERR_NONET` | the PAN link has no IP address |
| -9 | `NN_ERR_ABORTED` | aborted, cancelled, or the link dropped |
| -10 | `NN_ERR_URL` | malformed URL or unsupported scheme (only `http://` and `https://`) |
| -11 | `NN_ERR_BUSY` | all 16 request slots are in use |
| -12 | `NN_ERR_TOOBIG` | response larger than `max_body` |
